#include "cse_pass.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../analysis/effects.h"
#include "../analysis/purity.h"
#include "../ir/ir_module.h"
#include "../ir/ir_utils.h"
#include "../ir/location.h"
#include "../ir/statement.h"
#include "../ir/stmt_walk.h"

namespace cse {

// ===== Phase 1: Collect DAG nodes per statement =====

// Every node reachable from an expression root.
static void collectExprNodes(DAGNode* root, std::unordered_set<DAGNode*>& out) {
  if (!root) return;
  std::vector<DAGNode*> stack = {root};
  while (!stack.empty()) {
    DAGNode* n = stack.back();
    stack.pop_back();
    if (out.insert(n).second) {
      for (auto* op : n->operands) stack.push_back(op);
    }
  }
}

// Walk a statement tree and collect every DAGNode* that appears in an
// expression position, nested statements included. Each node is then recorded
// with the index of the top-level statement that contains it.
static void collectNodesFromStmt(StmtIR* stmt,
                                 std::unordered_set<DAGNode*>& out) {
  if (!stmt) return;
  forEachExpr(stmt, [&](DAGNode*& e) { collectExprNodes(e, out); });
  switch (stmt->kind) {
    case StmtIRKind::Block: {
      auto* block = static_cast<BlockIR*>(stmt);
      for (auto& s : block->stmts) collectNodesFromStmt(s.get(), out);
      break;
    }
    case StmtIRKind::ForLoop: {
      auto* f = static_cast<ForLoopIR*>(stmt);
      collectNodesFromStmt(f->init.get(), out);
      collectNodesFromStmt(f->body.get(), out);
      break;
    }
    case StmtIRKind::IfElse: {
      auto* ie = static_cast<IfElseIR*>(stmt);
      collectNodesFromStmt(ie->thenBranch.get(), out);
      collectNodesFromStmt(ie->elseBranch.get(), out);
      break;
    }
    // These kinds own no nested statements. Listed explicitly so a new
    // StmtIRKind is a compile error here rather than a silent skip.
    case StmtIRKind::ExprStmt:
    case StmtIRKind::Assign:
    case StmtIRKind::VarDecl:
    case StmtIRKind::Return:
      break;
  }
}

// How many distinct non-leaf nodes does the (top-level) statement list contain?
// The structural bound for the CSE fixpoint: each iteration extracts one
// candidate and replaces it everywhere, so no node can be extracted twice.
int countNonLeafNodes(BlockIR* block) {
  std::unordered_set<DAGNode*> seen;
  for (auto& s : block->stmts) {
    std::unordered_set<DAGNode*> nodes;
    collectNodesFromStmt(s.get(), nodes);
    for (auto* n : nodes)
      if (n->kind != NodeKind::Constant && n->kind != NodeKind::Variable)
        seen.insert(n);
  }
  return static_cast<int>(seen.size());
}

// ===== Nested (conditionally executed) node collection =====
// A subexpression that appears in a nested statement (inside an if/else/loop)
// must not be hoisted to the top level by CSE: that would speculate the
// computation. Such nodes are excluded from extraction.
//
// That statement-level rule is deliberately blunt. The *expression-level* lazy
// operators need a finer answer, because "hoist it out" is safe for most
// operands and unsafe for a few:
//
//   * `cond ? then : else` -- `then`/`else` are guarded, `cond` is not;
//   * `a && b` / `a || b` -- `b` is guarded, `a` is not.
//
// Hoisting a guarded operand evaluates it unconditionally. For `a * b` that
// yields the same value, so the extraction is still worth doing; for `1 / k` or
// `arr[i]` it can trap, so it must not happen. `isSpeculatable`
// (analysis/purity.h) is exactly that distinction, and it is the predicate the
// candidate filter consults for nodes in `guardedNodes`.
//
// Missing this was a silent miscompile: `k ? 1/k : 0` written twice had its
// `1/k` extracted to the top, so it ran unconditionally and trapped at k = 0.

// Every node reached through a lazy operator's guarded operand.
static void collectGuardedExprNodes(DAGNode* e,
                                    std::unordered_set<DAGNode*>& out) {
  if (!e) return;
  std::vector<DAGNode*> stack = {e};
  while (!stack.empty()) {
    DAGNode* n = stack.back();
    stack.pop_back();
    if (n->kind == NodeKind::Ternary && n->operands.size() == 3) {
      // The condition is always evaluated; only the two arms are guarded.
      collectExprNodes(n->operands[1], out);
      collectExprNodes(n->operands[2], out);
      stack.push_back(n->operands[0]);
      continue;
    }
    if (n->kind == NodeKind::BinaryOp &&
        (n->op == OpCode::LogicalAnd || n->op == OpCode::LogicalOr) &&
        n->operands.size() == 2) {
      collectExprNodes(n->operands[1], out);
      stack.push_back(n->operands[0]);
      continue;
    }
    for (auto* op : n->operands) stack.push_back(op);
  }
}

static void collectNestedNodes(StmtIR* stmt, bool nested,
                               std::unordered_set<DAGNode*>& out) {
  if (!stmt) return;
  // A loop owns its condition and update whatever the enclosing context is --
  // they do not run once at the top level -- so those always count as nested.
  // Everything else is nested only when the caller says so.
  if (nested || stmt->kind == StmtIRKind::ForLoop) {
    forEachExpr(stmt, [&](DAGNode*& e) { collectExprNodes(e, out); });
  }
  switch (stmt->kind) {
    case StmtIRKind::Block: {
      auto* b = static_cast<BlockIR*>(stmt);
      for (auto& s : b->stmts) collectNestedNodes(s.get(), nested, out);
      break;
    }
    case StmtIRKind::IfElse: {
      auto* ie = static_cast<IfElseIR*>(stmt);
      collectNestedNodes(ie->thenBranch.get(), true, out);
      collectNestedNodes(ie->elseBranch.get(), true, out);
      break;
    }
    case StmtIRKind::ForLoop: {
      auto* f = static_cast<ForLoopIR*>(stmt);
      collectNestedNodes(f->init.get(), true, out);
      collectNestedNodes(f->body.get(), true, out);
      break;
    }
    // These kinds own no nested statements (see collectNodesFromStmt).
    case StmtIRKind::ExprStmt:
    case StmtIRKind::Assign:
    case StmtIRKind::VarDecl:
    case StmtIRKind::Return:
      break;
  }
}

// ===== Write / dependency analysis =====
// The IR interns variables by name (IRModule::getVar), so reassigning a
// variable does NOT create a new node: two textually identical subexpressions
// stay the same DAG node even though they denote different values. Extracting
// such a node to a single definition point would therefore bind every later use
// to the value computed at that point, which is wrong whenever one of the
// variables it reads has been written in between. `collectWriteLocations` (in
// ir/location.h, shared with ValueProp) supplies the first half of that check.

// Is it safe to hoist `node` to just before statement `insertPos`, given that it
// is used by the statements in `uses`? Only if no statement strictly between the
// definition point and a later use writes a variable the node reads.
//
// The read is resolved through reference edges by `writeAffectsRead`: a node
// reading `s3` (a reference to `b`) is changed by a write to `b` even though the
// two roots differ.
static bool usesAreStable(DAGNode* node, const std::vector<size_t>& uses,
                          size_t insertPos,
                          const std::vector<LocationSet>& writes,
                          const AliasInfo& aliases) {
  std::unordered_set<std::string> deps;
  collectStableReadNames(node, deps);
  if (deps.empty()) return true;
  for (size_t u : uses) {
    if (u <= insertPos) continue;
    // The use statement itself is included: a write it performs can be
    // sequenced before the read (`arr[a + i] = i++` evaluates the right-hand
    // side first in C++17), so its own write set has to count. `writeAffectsRead`
    // is wildcard-aware, so an impure call's wildcard rejects the extraction.
    for (size_t k = insertPos; k <= u && k < writes.size(); ++k) {
      for (const std::string& d : deps) {
        if (aliases.writeAffectsRead(writes[k], d)) return false;
      }
    }
  }
  return true;
}

// ===== Phase 2: Replace all references to a target node with a variable =====
// The rewrite itself is shared with the other extraction passes (LICM); see
// replaceRefsInStmt in ir/ir_utils.h.

// ===== Main CSE Pass =====

void CSEPass::run(IRModule& module) {
  auto* root = module.body.get();
  if (!root || root->kind != StmtIRKind::Block) return;

  auto* block = static_cast<BlockIR*>(root);

  // Reference aliases for the whole function: a write through a reference local
  // also writes its referent, so an extraction reading the referent is not
  // hoisted across it (ir/location.h).
  AliasInfo aliases =
      AliasInfo::build(root, &module.funcSig, _crossAliasable);

  // The extraction loop used to rescan every statement several times per
  // extracted candidate (node sets, nested/guarded sets, write sets, then a
  // second scan for the insertion point), which is O(candidates * statements).
  // The state below is built once and maintained incrementally:
  //
  //   nodeToStmts   non-leaf node -> top-level statement positions using it
  //   writesPerStmt aligned with block->stmts; a fresh temporary writes nothing
  //   nestedNodes   invariant: an extraction is top-level and cannot remove a
  //                 nested occurrence (a nested candidate was filtered out)
  //   guardedNodes  rebuilt only when the extracted node was itself guarded;
  //                 moving a guarded subtree into its own initializer preserves
  //                 the guard for the arms
  //
  // The extraction still replaces one candidate per iteration: a new temporary
  // can change the statement count of a subexpression, so the candidate set is
  // rebuilt from the maintained index rather than guessed in one pass.
  std::unordered_map<DAGNode*, std::vector<size_t>> nodeToStmts;
  std::vector<LocationSet> writesPerStmt(block->stmts.size());
  for (size_t i = 0; i < block->stmts.size(); i++) {
    writesPerStmt[i] = aliases.writtenBy(block->stmts[i].get());
    std::unordered_set<DAGNode*> nodes;
    collectNodesFromStmt(block->stmts[i].get(), nodes);
    for (DAGNode* node : nodes) {
      if (node->kind != NodeKind::Constant && node->kind != NodeKind::Variable)
        nodeToStmts[node].push_back(i);
    }
  }

  std::unordered_set<DAGNode*> nestedNodes;
  for (auto& s : block->stmts) collectNestedNodes(s.get(), false, nestedNodes);

  std::unordered_set<DAGNode*> guardedNodes;
  auto rebuildGuarded = [&]() {
    guardedNodes.clear();
    // A loop's cond/update and an if's branches are statement-level nested;
    // they never reach this set. An if's *condition* runs only when control
    // reaches the if, and its lazy operators short-circuit exactly like the
    // ones in an ordinary expression -- `if (p && (10 / k))` must not hoist the
    // division unconditionally. Mark the whole condition tree guarded;
    // `isSpeculatable` still admits a pure product. A bare `{ }` block runs
    // unconditionally, so its statements are top-level for this purpose.
    std::vector<StmtIR*> work;
    for (auto& s : block->stmts) work.push_back(s.get());
    while (!work.empty()) {
      StmtIR* s = work.back();
      work.pop_back();
      if (s->kind == StmtIRKind::IfElse) {
        collectExprNodes(static_cast<IfElseIR*>(s)->cond, guardedNodes);
        continue;
      }
      if (s->kind == StmtIRKind::ForLoop) continue;  // nested already covers it
      if (s->kind == StmtIRKind::Block) {
        for (auto& sub : static_cast<BlockIR*>(s)->stmts)
          work.push_back(sub.get());
        continue;
      }
      forEachExpr(s, [&](DAGNode*& e) {
        collectGuardedExprNodes(e, guardedNodes);
      });
    }
  };
  rebuildGuarded();

  // The bound is structural: each iteration extracts one candidate and that
  // node is then replaced everywhere, so it can never be a candidate again --
  // the number of distinct non-leaf nodes bounds the extractions. The old cap
  // of 100 silently truncated a region with more independent opportunities
  // (150 shared products produced only 100 temporaries), so the result depended
  // on how many times the pipeline ran.
  const int maxIterations = 1 + countNonLeafNodes(block);

  // Bound the node pool as well as the iteration count. Each extraction
  // rebuilds the affected parent chains, and the pool never shrinks, so a
  // shared additive chain (a few thousand candidates, each rebuilding a long
  // chain) allocated hundreds of thousands of nodes and churned for seconds
  // even though the structural bound was "only" a few thousand iterations.
  // Past the allowance the pass stops extracting; the region is still emitted
  // with the sharing it has.
  const std::size_t nodeBudget = module.nodeCount() + 65536;
  for (int iteration = 0; iteration < maxIterations; ++iteration) {
    if (module.nodeCount() > nodeBudget) break;
    struct CSECandidate {
      DAGNode* node;
      std::vector<size_t> stmts;
    };
    std::vector<CSECandidate> candidates;
    for (auto& [node, stmtIndices] : nodeToStmts) {
      if (stmtIndices.size() < 2) continue;
      if (nestedNodes.count(node)) continue;
      // A node reached only through a lazy operator's guarded operand would be
      // evaluated unconditionally once hoisted. That is allowed exactly when
      // the evaluation cannot trap; `1/k` and `arr[i]` are refused.
      if (guardedNodes.count(node) && !isSpeculatable(node)) continue;
      std::vector<size_t> stmts = stmtIndices;
      std::sort(stmts.begin(), stmts.end());
      stmts.erase(std::unique(stmts.begin(), stmts.end()), stmts.end());
      if (stmts.size() < 2) continue;
      candidates.push_back({node, std::move(stmts)});
    }

    if (candidates.empty()) break;

    // Sort by benefit: prefer nodes that appear in more statements, breaking
    // ties by node id. The candidate vector is built by iterating an
    // unordered_map keyed on pointers, so without a deterministic tie-break the
    // chosen extraction (and thus the emitted code) would depend on heap layout.
    std::sort(candidates.begin(), candidates.end(),
              [](const CSECandidate& a, const CSECandidate& b) {
                if (a.stmts.size() != b.stmts.size())
                  return a.stmts.size() > b.stmts.size();
                return a.node->id < b.node->id;
              });

    bool changed = false;
    for (auto& cand : candidates) {
      DAGNode* target = cand.node;

      // Reject the candidate if any of the variables it reads is written
      // between the definition point and a later use. `stmts` is sorted and
      // deduplicated, so front() is where the definition would be inserted.
      if (!usesAreStable(target, cand.stmts, cand.stmts.front(), writesPerStmt,
                         aliases))
        continue;

      // Create variable name. `freshName` is the one authority for invented
      // names: without it a user variable spelled `_cse_0_7` would *be* the
      // extracted temporary (variables are interned by name), and the user's
      // value would be propagated into every use of the shared expression.
      std::string varName = module.freshName(
          "_cse_" + std::to_string(iteration) + "_" +
          std::to_string(target->id));

      // Create the variable node (via getVar for proper caching). The alias
      // info was built before this declaration existed, so tell it that the
      // fresh temporary is private storage -- otherwise the next candidate
      // would treat the name as an unmodeled external root and refuse to share
      // anything that reads it.
      DAGNode* varNode = module.getVar(varName);
      aliases.notePrivateRoot(varName);

      // Create VarDecl for the extracted expression
      auto decl = std::make_unique<VarDeclIR>();
      decl->type = "auto";
      decl->aliasClass = AliasClass::PrivateLocal;
      decl->name = varName;
      decl->init = target;

      // Replace the target only in the statements that use it. A candidate in
      // `nestedNodes` was filtered out above, so it has no occurrence inside a
      // nested statement; `cand.stmts` is the complete use list.
      //
      // A replacement rebuilds the parent nodes through the factory, so the old
      // parent disappears and a new one appears. Diff each affected statement's
      // node set before/after rather than assuming only the target's subtree
      // changed: otherwise a rebuilt ternary/call would stay in the index under
      // its old identity and be extracted a second time.
      for (size_t stmtIndex : cand.stmts) {
        std::unordered_set<DAGNode*> oldNodes;
        collectNodesFromStmt(block->stmts[stmtIndex].get(), oldNodes);
        replaceRefsInStmt(module, block->stmts[stmtIndex].get(), target,
                          varNode);
        std::unordered_set<DAGNode*> newNodes;
        collectNodesFromStmt(block->stmts[stmtIndex].get(), newNodes);

        for (DAGNode* node : oldNodes) {
          if (node->kind == NodeKind::Constant ||
              node->kind == NodeKind::Variable)
            continue;
          if (newNodes.count(node)) continue;
          auto it = nodeToStmts.find(node);
          if (it == nodeToStmts.end()) continue;
          std::vector<size_t>& vec = it->second;
          vec.erase(std::remove(vec.begin(), vec.end(), stmtIndex), vec.end());
          if (vec.empty()) nodeToStmts.erase(it);
        }
        for (DAGNode* node : newNodes) {
          if (node->kind == NodeKind::Constant ||
              node->kind == NodeKind::Variable)
            continue;
          if (oldNodes.count(node)) continue;
          nodeToStmts[node].push_back(stmtIndex);
        }
      }

      // The extracted subtree becomes the new declaration's initializer; index
      // it after the declaration is inserted.
      std::unordered_set<DAGNode*> targetNodes;
      collectExprNodes(target, targetNodes);
      std::vector<DAGNode*> targetNonLeaf;
      for (DAGNode* node : targetNodes) {
        if (node->kind != NodeKind::Constant && node->kind != NodeKind::Variable)
          targetNonLeaf.push_back(node);
      }

      // The definition has to precede its first use. `cand.stmts` is sorted and
      // deduplicated, so its front is exactly that statement; no second scan of
      // the block is needed.
      const size_t insertPos = cand.stmts.front();
      block->stmts.insert(block->stmts.begin() + insertPos, std::move(decl));
      writesPerStmt.insert(writesPerStmt.begin() + insertPos, LocationSet{});

      // Every surviving statement at or after the insertion moved one slot
      // right; shift the maintained indices in one pass.
      for (auto& [node, vec] : nodeToStmts) {
        for (size_t& idx : vec) {
          if (idx >= insertPos) ++idx;
        }
      }
      // The new declaration's initializer is the extracted subtree.
      for (DAGNode* node : targetNonLeaf) nodeToStmts[node].push_back(insertPos);

      // Moving a guarded subtree into its own initializer preserves the guard
      // for its arms; the only node whose guarded status changes is the
      // extracted root, and only when it was itself guarded.
      if (guardedNodes.count(target)) rebuildGuarded();

      changed = true;

      // Only extract one candidate per iteration: the replacement can change
      // the statement count of a subexpression, so the candidate set is rebuilt
      // from the updated index.
      break;
    }

    if (!changed) break;
  }
}

}  // namespace cse
