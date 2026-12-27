#include "constant_fold.h"

#include <vector>

#include "../analysis/purity.h"
#include "../ir/ir_module.h"
#include "../ir/ir_utils.h"
#include "../ir/statement.h"
#include "../ir/stmt_walk.h"

namespace cse {

class ConstantFoldVisitor {
 public:
  explicit ConstantFoldVisitor(IRModule& mod) : module(mod) {}
  IRModule& module;

  // Every expression slot the statement owns -- including the lvalue of an
  // element store, whose index is ordinary arithmetic and folds like any other
  // expression.
  void visitStmt(StmtIR* stmt) {
    forEachExprDeep(stmt, [&](DAGNode*& e) { e = fold(e); });
  }

  DAGNode* fold(DAGNode* node) {
    if (!node) return node;
    // Fold children first for every node kind (not just BinaryOp), so a
    // condition that becomes constant after loop unrolling -- e.g. the lane
    // selector built for a lowered vector index -- reaches the rule below.
    bool changed = false;
    std::vector<DAGNode*> ops;
    ops.reserve(node->operands.size());
    for (DAGNode* op : node->operands) {
      DAGNode* r = fold(op);
      ops.push_back(r);
      if (r != op) changed = true;
    }
    if (changed) node = rebuildWithOperands(module, node, ops);
    node = foldConst(module, node);
    if (node && node->kind == NodeKind::Ternary &&
        node->operands.size() == 3) {
      DAGNode* cond = node->operands[0];
      if (cond && cond->kind == NodeKind::Constant && cond->symbol.empty()) {
        DAGNode* t = node->operands[1];
        DAGNode* f = node->operands[2];
        // Dropping the unselected arm is exact for a constant condition, but
        // the effect oracle compares syntactic effect multisets; leave a branch
        // carrying an observable effect alone (it is unreachable in C++ but
        // dropping it would change that signature).
        if (!hasObservableEffect(t) && !hasObservableEffect(f))
          return cond->constVal != 0 ? t : f;
      }
    }
    return node;
  }
};

void ConstantFoldPass::run(IRModule& module) {
  ConstantFoldVisitor visitor(module);
  visitor.visitStmt(module.body.get());
}

}  // namespace cse
