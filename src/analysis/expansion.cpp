#include "expansion.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../ir/dag_node.h"
#include "../ir/ir_module.h"
#include "../ir/statement.h"
#include "../ir/stmt_walk.h"

namespace cse {

namespace {

// Saturate at `cap` instead of wrapping. The caps passed here are limit + 1, so
// "at the cap" already means "over the budget".
std::size_t satAdd(std::size_t a, std::size_t b, std::size_t cap) {
  if (a >= cap || b >= cap - a) return cap;
  return a + b;
}

std::size_t countStatements(const StmtIR* stmt) {
  if (!stmt) return 0;
  std::size_t n = 0;
  std::vector<const StmtIR*> stack{stmt};
  while (!stack.empty()) {
    const StmtIR* s = stack.back();
    stack.pop_back();
    ++n;
    switch (s->kind) {
      case StmtIRKind::Block:
        for (const auto& sub : static_cast<const BlockIR*>(s)->stmts)
          stack.push_back(sub.get());
        break;
      case StmtIRKind::ForLoop: {
        const auto* f = static_cast<const ForLoopIR*>(s);
        if (f->init) stack.push_back(f->init.get());
        if (f->body) stack.push_back(f->body.get());
        break;
      }
      case StmtIRKind::IfElse: {
        const auto* ie = static_cast<const IfElseIR*>(s);
        if (ie->thenBranch) stack.push_back(ie->thenBranch.get());
        if (ie->elseBranch) stack.push_back(ie->elseBranch.get());
        break;
      }
      case StmtIRKind::ExprStmt:
      case StmtIRKind::Assign:
      case StmtIRKind::VarDecl:
      case StmtIRKind::Return:
        break;
    }
  }
  return n;
}

}  // namespace

ExpansionStats measureExpansion(const IRModule& module,
                                const ExpansionBudget& budget) {
  ExpansionStats stats;
  if (!module.body) return stats;

  const std::size_t refCap = budget.maxEmittedRefs + 1;
  const std::size_t depthCap = budget.maxExprDepth + 1;

  stats.statements = countStatements(module.body.get());
  if (stats.statements > budget.maxStatements) {
    stats.exceeded = true;
    return stats;
  }

  // Every expression slot contributes one reference to its root. A root used
  // by two slots (or two statements) accumulates two references here.
  std::unordered_map<DAGNode*, std::size_t> refs;
  forEachExprDeep(module.body.get(), [&](DAGNode*& e) {
    if (!e) return;
    std::size_t& r = refs[e];
    r = satAdd(r, 1, refCap);
  });

  // Post-order over the reachable DAG (children before parents), iteratively.
  std::vector<DAGNode*> post;
  std::unordered_set<DAGNode*> visited;
  std::unordered_map<DAGNode*, std::size_t> nextOperand;
  std::vector<DAGNode*> stack;
  for (const auto& entry : refs) {
    if (visited.insert(entry.first).second) stack.push_back(entry.first);
  }
  while (!stack.empty()) {
    DAGNode* n = stack.back();
    std::size_t& i = nextOperand[n];
    if (i < n->operands.size()) {
      DAGNode* child = n->operands[i++];
      if (visited.insert(child).second) stack.push_back(child);
    } else {
      post.push_back(n);
      stack.pop_back();
    }
  }

  stats.nodes = post.size();
  if (stats.nodes > budget.maxNodes) {
    stats.exceeded = true;
    return stats;
  }

  // Depth needs children first (post order); multiplicities need parents first
  // (reverse post order). Two passes over the same order.
  std::unordered_map<DAGNode*, std::size_t> depth;
  for (DAGNode* n : post) {
    std::size_t d = 1;
    for (DAGNode* op : n->operands) {
      auto di = depth.find(op);
      if (di != depth.end()) d = std::max(d, di->second + 1);
    }
    depth[n] = std::min(d, depthCap);
    stats.maxExprDepth = std::max(stats.maxExprDepth, depth[n]);
  }
  if (stats.maxExprDepth >= depthCap) {
    stats.exceeded = true;
    return stats;
  }

  // Parents before children: propagate each node's reference count to its
  // operands. Summing the per-node references gives the expanded count.
  for (auto it = post.rbegin(); it != post.rend(); ++it) {
    DAGNode* n = *it;
    const std::size_t ref = refs[n];
    stats.emittedRefs = satAdd(stats.emittedRefs, ref, refCap);
    if (stats.emittedRefs >= refCap) {
      stats.exceeded = true;
      return stats;
    }
    for (DAGNode* op : n->operands) {
      std::size_t& r = refs[op];
      r = satAdd(r, ref, refCap);
    }
  }

  return stats;
}

}  // namespace cse
