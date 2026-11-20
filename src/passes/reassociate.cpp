#include "reassociate.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../analysis/purity.h"
#include "../ir/dag_node.h"
#include "../ir/ir_module.h"
#include "../ir/ir_utils.h"
#include "../ir/stmt_walk.h"
#include "../ir/statement.h"

namespace cse {

namespace {

using SignedTerm = std::pair<int, DAGNode*>;  // sign (+1/-1), term

// The most terms one additive root may expand to. Reassociation rebuilds the
// chain with one node per term, so a shared additive DAG (`v = v + v` unrolled
// by LoopUnroll) would materialize 2^N nodes and a chain of that depth. The
// expanded count is not the node count: a 12-iteration shared chain has O(12)
// nodes and 4096 terms. Past the cap the pass declines that root and leaves the
// shared DAG for the region budget / iterative walks to handle.
constexpr std::size_t kMaxReassocTerms = 4096;

bool isAdditive(DAGNode* n) {
  return n && n->kind == NodeKind::BinaryOp &&
         (n->op == OpCode::Add || n->op == OpCode::Sub);
}

// Flatten an additive expression into signed terms, stopping at `cap` terms.
// Returns false when the expression expands past the cap; `out` then holds an
// arbitrary prefix and must be discarded. Iterative so a deep source chain
// cannot overflow the C++ stack before the cap is reached.
bool flattenCapped(DAGNode* root, std::vector<SignedTerm>& out,
                   std::size_t cap) {
  struct Item {
    DAGNode* node;
    int sign;
  };
  std::vector<Item> stack{{root, +1}};
  while (!stack.empty()) {
    Item item = stack.back();
    stack.pop_back();
    DAGNode* n = item.node;
    if (n->kind == NodeKind::BinaryOp && n->op == OpCode::Add) {
      // Push right first so the left subtree is processed first (source order).
      stack.push_back({n->operands[1], item.sign});
      stack.push_back({n->operands[0], item.sign});
    } else if (n->kind == NodeKind::BinaryOp && n->op == OpCode::Sub) {
      stack.push_back({n->operands[1], -item.sign});
      stack.push_back({n->operands[0], item.sign});
    } else if (n->kind == NodeKind::UnaryOp && n->op == OpCode::Neg &&
               !isIncDec(n)) {
      stack.push_back({n->operands[0], -item.sign});
    } else {
      if (out.size() == cap) return false;
      out.push_back({item.sign, n});
    }
  }
  return true;
}

// A signed term key for frequency counting.
using TermKey = std::pair<int, uint32_t>;  // sign, node id

// Collect the signed terms of every maximal additive expression under `root`.
// Iterative with a per-root visited set: a shared DAG is visited once (the old
// per-path recursion was exponential), and an over-cap additive subtree
// contributes no frequency because the rewrite will decline it.
void collectFreq(DAGNode* root, std::set<TermKey>& seen) {
  std::vector<DAGNode*> stack{root};
  std::unordered_set<DAGNode*> visited;
  while (!stack.empty()) {
    DAGNode* n = stack.back();
    stack.pop_back();
    if (!visited.insert(n).second) continue;
    if (isAdditive(n)) {
      std::vector<SignedTerm> terms;
      if (!flattenCapped(n, terms, kMaxReassocTerms)) continue;
      for (auto& t : terms) {
        seen.insert({t.first, t.second->id});
        // The flatten covered the additive spine, but a term may itself be a
        // non-additive expression containing a nested additive chain
        // (`Mul(Add(a,b), c)`). Descend into the terms so that chain is counted
        // too, as the old per-path recursion did. Leaves need no descent.
        if (t.second->kind != NodeKind::Constant &&
            t.second->kind != NodeKind::Variable)
          stack.push_back(t.second);
      }
      continue;
    }
    for (auto* op : n->operands) stack.push_back(op);
  }
}

void collectFreqStmt(StmtIR* stmt, std::map<TermKey, int>& freq) {
  forEachExprDeep(stmt, [&](DAGNode*& e) {
    if (!e) return;
    std::set<TermKey> seen;
    collectFreq(e, seen);
    for (auto& k : seen) freq[k]++;
  });
}

class ReassociateVisitor {
 public:
  ReassociateVisitor(IRModule& mod, const std::map<TermKey, int>& f)
      : module(mod), freq(f) {}

  IRModule& module;
  const std::map<TermKey, int>& freq;

  void visitStmt(StmtIR* stmt) {
    forEachExprDeep(stmt, [&](DAGNode*& e) { e = rewrite(e); });
  }

  // Memoised: a shared DAG would otherwise be rewritten once per occurrence,
  // which is exponential in a chain of shared operands. The rewrite is
  // context-free and the module interns rebuilt nodes, so reusing the result for
  // every occurrence preserves the output while making the walk O(V) plus one
  // capped flatten per distinct additive node.
  DAGNode* rewrite(DAGNode* node) {
    if (!node) return node;
    auto it = _rewritten.find(node);
    if (it != _rewritten.end()) return it->second;
    DAGNode* result = rewriteImpl(node);
    _rewritten[node] = result;
    return result;
  }

 private:
  std::unordered_map<DAGNode*, DAGNode*> _rewritten;

  DAGNode* rewriteImpl(DAGNode* node) {
    if (isAdditive(node)) {
      std::vector<SignedTerm> terms;
      // Decline an additive root whose expanded term count exceeds the cap:
      // rebuilding it would materialize one node per term and a chain of that
      // depth. Leaves the node unchanged; a nested additive subtree under a
      // non-additive parent is still visited through the other branch.
      if (!flattenCapped(node, terms, kMaxReassocTerms)) return node;

      // Reordering an additive chain changes the *evaluation order of its
      // terms*, and C++ leaves that order unspecified only for side-effect-free
      // operands. A term with an observable effect (an impure call, a `++`) can
      // read or write state another term reads, so sorting the chain can change
      // the result: `state + f() + state` (f writes state) is 1+1+2 with the
      // source order, but 1+1+1 once both pure reads are sorted ahead of the
      // call. That is a silent miscompile, and the effect-preservation oracle
      // cannot see it -- the effect multiset is unchanged, only its position is.
      //
      // Leave such a chain alone. (This is independent of the floating-point
      // licence that gates the pass: even with reassociation licensed, moving an
      // effect past a read is a sequencing change, not a rounding change.)
      bool anyEffect = false;
      for (auto& [sign, term] : terms) {
        if (hasObservableEffect(term)) {
          anyEffect = true;
          break;
        }
      }
      if (anyEffect) {
        // Still recurse: a nested additive chain without effects may be
        // reorderable on its own.
        bool changed = false;
        std::vector<DAGNode*> newOps;
        for (auto* op : node->operands) {
          DAGNode* r = rewrite(op);
          newOps.push_back(r);
          if (r != op) changed = true;
        }
        if (!changed) return node;
        return rebuildWithOperands(module, node, newOps);
      }

      struct Item {
        int sign;
        DAGNode* rewritten;
        int count;
        uint32_t id;
      };
      std::vector<Item> items;
      items.reserve(terms.size());
      for (auto& [sign, term] : terms) {
        DAGNode* rw = rewrite(term);
        auto it = freq.find({sign, term->id});
        int cnt = (it == freq.end()) ? 0 : it->second;
        items.push_back({sign, rw, cnt, term->id});
      }

      std::stable_sort(items.begin(), items.end(),
                       [](const Item& a, const Item& b) {
                         if (a.count != b.count) return a.count > b.count;
                         return a.id < b.id;
                       });

      DAGNode* acc = nullptr;
      for (auto& it : items) {
        DAGNode* term = it.rewritten;
        if (!acc) {
          acc = (it.sign > 0) ? term : module.createUnaryOp(OpCode::Neg, term);
        } else {
          acc = module.createBinaryOp(
              it.sign > 0 ? OpCode::Add : OpCode::Sub, acc, term);
        }
      }
      return acc ? acc : node;
    }

    // Non-additive: recurse into operands and rebuild.
    bool changed = false;
    std::vector<DAGNode*> newOps;
    for (auto* op : node->operands) {
      DAGNode* r = rewrite(op);
      newOps.push_back(r);
      if (r != op) changed = true;
    }
    if (!changed) return node;

    // Rebuild through the one shared kind -> factory mapping (ir_utils.h). This
    // private copy knew fewer kinds than the shared one, so a rewrite inside a
    // cast or a conditional was silently dropped.
    return rebuildWithOperands(module, node, newOps);
  }
};

}  // namespace

void ReassociatePass::run(IRModule& module) {
  std::map<TermKey, int> freq;
  collectFreqStmt(module.body.get(), freq);
  ReassociateVisitor visitor(module, freq);
  visitor.visitStmt(module.body.get());
}

}  // namespace cse
