#include "licm.h"

#include <cstddef>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../analysis/purity.h"
#include "../ir/ir_module.h"
#include "../ir/ir_utils.h"
#include "../ir/location.h"
#include "../ir/statement.h"
#include "../ir/stmt_walk.h"

namespace cse {
namespace {

// Every name the loop introduces (its init and its body, including nested
// scopes). A candidate reading one of these must not move to the preheader: the
// name is not in scope there.
void collectDeclNames(const StmtIR* stmt, std::unordered_set<std::string>& out) {
  if (!stmt) return;
  switch (stmt->kind) {
    case StmtIRKind::VarDecl: {
      const auto* decl = static_cast<const VarDeclIR*>(stmt);
      if (!decl->name.empty()) out.insert(decl->name);
      break;
    }
    case StmtIRKind::Block:
      for (const auto& s : static_cast<const BlockIR*>(stmt)->stmts)
        collectDeclNames(s.get(), out);
      break;
    case StmtIRKind::ForLoop: {
      const auto* loop = static_cast<const ForLoopIR*>(stmt);
      collectDeclNames(loop->init.get(), out);
      collectDeclNames(loop->body.get(), out);
      break;
    }
    case StmtIRKind::IfElse: {
      const auto* ie = static_cast<const IfElseIR*>(stmt);
      collectDeclNames(ie->thenBranch.get(), out);
      collectDeclNames(ie->elseBranch.get(), out);
      break;
    }
    case StmtIRKind::ExprStmt:
    case StmtIRKind::Assign:
    case StmtIRKind::Return:
      break;
  }
}

void collectExprNodes(DAGNode* root, std::unordered_set<DAGNode*>& out) {
  if (!root) return;
  std::vector<DAGNode*> stack = {root};
  while (!stack.empty()) {
    DAGNode* node = stack.back();
    stack.pop_back();
    if (out.insert(node).second) {
      for (DAGNode* op : node->operands) stack.push_back(op);
    }
  }
}

// Number of distinct nodes reachable from the loop expressions the pass
// searches (cond/update/updateRhs and the body; the init is deliberately
// excluded). Every hoist replaces at least one such node with a leaf, so this
// is a structural bound on the number of iterations.
int countSearchNodes(ForLoopIR* loop) {
  std::unordered_set<DAGNode*> seen;
  forEachExpr(loop, [&](DAGNode*& e) { collectExprNodes(e, seen); });
  forEachExprDeep(loop->body.get(),
                  [&](DAGNode*& e) { collectExprNodes(e, seen); });
  return static_cast<int>(seen.size());
}

struct HoistCtx {
  const AliasInfo& aliases;
  const LocationSet& loopWrites;
  const std::unordered_set<std::string>& declared;
};

// Is `node` safe to evaluate once, immediately before the loop?
bool isHoistable(DAGNode* node, const HoistCtx& ctx) {
  if (!node) return false;
  // Leaves carry no work; hoisting one would only add a copy.
  if (node->kind == NodeKind::Constant || node->kind == NodeKind::Variable)
    return false;
  // Deep purity: `pure` is per-node and does not propagate, so `f() + 1` is a
  // shallow-pure BinaryOp over an impure call.
  if (!isReferentiallyTransparent(node)) return false;
  // A rewrite that discards this node's value would drop the effect; an
  // assignment spelled as an expression is the non-obvious case (`pure` is true
  // but it writes its target).
  if (hasObservableEffect(node)) return false;
  // The loop may execute zero times. `1/k` and a memory access are transparent
  // but not speculatable; a whole ternary keeps its own guard, so it is allowed
  // when its condition is speculatable.
  if (!isSpeculatable(node)) return false;

  std::unordered_set<std::string> reads;
  collectStableReadNames(node, reads);
  for (const std::string& name : reads) {
    if (ctx.declared.count(name)) return false;
    if (ctx.aliases.writeAffectsRead(ctx.loopWrites, name)) return false;
  }
  return true;
}

// Find the outermost invariant subexpression in one expression tree.
DAGNode* findCandidate(DAGNode* node, const HoistCtx& ctx) {
  if (!node) return nullptr;
  if (isHoistable(node, ctx)) return node;
  for (DAGNode* op : node->operands) {
    if (DAGNode* candidate = findCandidate(op, ctx)) return candidate;
  }
  return nullptr;
}

// Search the loop's condition/update and its body, but never its init: the init
// runs before the loop, so a value found there cannot be moved to a preheader
// that precedes it. `forEachExpr` on the loop visits cond/update/updateRhs.
DAGNode* findCandidateInLoop(ForLoopIR* loop, const HoistCtx& ctx) {
  DAGNode* found = nullptr;
  auto search = [&](DAGNode*& e) {
    if (!found) found = findCandidate(e, ctx);
  };
  forEachExpr(loop, search);
  forEachExprDeep(loop->body.get(), search);
  return found;
}

// Create `auto _licm_N = <candidate>;` immediately before the loop and replace
// every occurrence inside the loop (including a shared occurrence in the init)
// with that variable.
void hoistOne(IRModule& module, BlockIR* block, std::size_t index,
              DAGNode* candidate, AliasInfo& aliases) {
  auto* loop = static_cast<ForLoopIR*>(block->stmts[index].get());

  auto decl = std::make_unique<VarDeclIR>();
  decl->type = "auto";
  decl->aliasClass = AliasClass::PrivateLocal;
  decl->triviallyDeletable = true;
  decl->name = module.freshName("_licm_" + std::to_string(candidate->id));
  decl->init = candidate;
  DAGNode* temp = module.getVar(decl->name);
  aliases.notePrivateRoot(decl->name);

  replaceRefsInStmt(module, loop, candidate, temp);
  block->stmts.insert(block->stmts.begin() + static_cast<std::ptrdiff_t>(index),
                      std::move(decl));
}

void hoistFromLoop(IRModule& module, BlockIR* block, std::size_t index,
                   AliasInfo& aliases) {
  auto* loop = static_cast<ForLoopIR*>(block->stmts[index].get());

  std::unordered_set<std::string> declared;
  collectDeclNames(loop->init.get(), declared);
  collectDeclNames(loop->body.get(), declared);

  // `writtenBy` covers init/cond/update/body (forEachExpr visits the loop's
  // expression slots, and the ForLoop case adds the normalized update root) and
  // closes the set over reference edges.
  const LocationSet loopWrites = aliases.writtenBy(loop);
  const HoistCtx ctx{aliases, loopWrites, declared};

  int remaining = 1 + countSearchNodes(loop);
  while (remaining-- > 0) {
    DAGNode* candidate = findCandidateInLoop(loop, ctx);
    if (!candidate) break;
    hoistOne(module, block, index, candidate, aliases);
    // The declaration was inserted before the loop; the loop moved one slot
    // right, and its ForLoopIR object is stable (the vector holds unique_ptrs).
    ++index;
  }
}

void visitNested(IRModule& module, StmtIR* stmt, AliasInfo& aliases);

void visitBlock(IRModule& module, BlockIR* block, AliasInfo& aliases) {
  // Inner scopes first, so an invariant hoisted out of an inner loop can then
  // be considered by an enclosing loop.
  for (auto& stmt : block->stmts) visitNested(module, stmt.get(), aliases);

  // Back to front: inserting a preheader declaration moves the loop right but
  // leaves every earlier index untouched.
  for (std::size_t i = block->stmts.size(); i-- > 0;) {
    if (block->stmts[i]->kind != StmtIRKind::ForLoop) continue;
    hoistFromLoop(module, block, i, aliases);
  }
}

void visitNested(IRModule& module, StmtIR* stmt, AliasInfo& aliases) {
  if (!stmt) return;
  switch (stmt->kind) {
    case StmtIRKind::Block:
      visitBlock(module, static_cast<BlockIR*>(stmt), aliases);
      break;
    case StmtIRKind::ForLoop:
      // The loop's own body may be a block with more loops. The loop itself is
      // hoisted by its parent Block (a single-statement body uses the parent
      // Block as preheader).
      visitNested(module, static_cast<ForLoopIR*>(stmt)->body.get(), aliases);
      break;
    case StmtIRKind::IfElse: {
      auto* ie = static_cast<IfElseIR*>(stmt);
      visitNested(module, ie->thenBranch.get(), aliases);
      visitNested(module, ie->elseBranch.get(), aliases);
      break;
    }
    case StmtIRKind::ExprStmt:
    case StmtIRKind::Assign:
    case StmtIRKind::VarDecl:
    case StmtIRKind::Return:
      break;
  }
}

}  // namespace

void LICMPass::run(IRModule& module) {
  if (!module.body || module.body->kind != StmtIRKind::Block) return;
  AliasInfo aliases = AliasInfo::build(module.body.get(), &module.funcSig,
                                       _crossAliasable);
  visitBlock(module, static_cast<BlockIR*>(module.body.get()), aliases);
}

}  // namespace cse
