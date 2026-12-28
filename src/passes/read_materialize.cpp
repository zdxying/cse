#include "read_materialize.h"

#include <cstddef>
#include <string>
#include <unordered_map>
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

bool exprHasCallOrTrap(const DAGNode* n) {
  if (!n) return false;
  if (n->kind == NodeKind::Call) return true;
  if (n->kind == NodeKind::BinaryOp && n->operands.size() == 2 &&
      (n->op == OpCode::Div || n->op == OpCode::Mod)) {
    const DAGNode* divisor = n->operands[1];
    if (!divisor || divisor->kind != NodeKind::Constant ||
        divisor->constVal == 0)
      return true;
  }
  for (const DAGNode* op : n->operands)
    if (exprHasCallOrTrap(op)) return true;
  return false;
}

bool statementHasEffectOrTrap(StmtIR* stmt) {
  bool bad = false;
  forEachExpr(stmt, [&](DAGNode*& e) {
    if (!e || bad) return;
    if (hasObservableEffect(e) || exprHasCallOrTrap(e)) bad = true;
  });
  return bad;
}

bool segmentEligible(StmtIR* stmt) {
  if (!stmt) return false;
  switch (stmt->kind) {
    case StmtIRKind::Assign:
      return !statementHasEffectOrTrap(stmt);
    case StmtIRKind::VarDecl: {
      auto* d = static_cast<VarDeclIR*>(stmt);
      if (!d->triviallyDeletable) return false;
      return !hasObservableEffect(d->init) && !exprHasCallOrTrap(d->init);
    }
    case StmtIRKind::Block:
    case StmtIRKind::ForLoop:
    case StmtIRKind::IfElse:
    case StmtIRKind::ExprStmt:
    case StmtIRKind::Return:
      return false;
  }
  return false;
}

void collectArrayLoads(DAGNode* n, std::vector<DAGNode*>& out,
                       std::unordered_map<DAGNode*, int>& firstUse,
                       std::unordered_map<DAGNode*, int>& lastUse,
                       std::unordered_set<DAGNode*>& seen, int stmtIndex,
                       bool guarded) {
  if (!n || guarded) return;
  if (n->kind == NodeKind::ArrayAccess) {
    if (n->operands.size() == 2 && n->operands[0] &&
        n->operands[0]->kind == NodeKind::Variable) {
      if (firstUse.find(n) == firstUse.end()) {
        out.push_back(n);
        firstUse.emplace(n, stmtIndex);
      }
      lastUse[n] = stmtIndex;
    }
    // Only the outermost access is materialized; its index expression moves
    // with it.
    return;
  }
  if (!seen.insert(n).second) return;
  if (n->kind == NodeKind::Ternary && n->operands.size() == 3) {
    collectArrayLoads(n->operands[0], out, firstUse, lastUse, seen, stmtIndex,
                      false);
    collectArrayLoads(n->operands[1], out, firstUse, lastUse, seen, stmtIndex,
                      true);
    collectArrayLoads(n->operands[2], out, firstUse, lastUse, seen, stmtIndex,
                      true);
    return;
  }
  if (n->kind == NodeKind::BinaryOp && n->operands.size() == 2 &&
      (n->op == OpCode::LogicalAnd || n->op == OpCode::LogicalOr)) {
    collectArrayLoads(n->operands[0], out, firstUse, lastUse, seen, stmtIndex,
                      false);
    collectArrayLoads(n->operands[1], out, firstUse, lastUse, seen, stmtIndex,
                      true);
    return;
  }
  if (n->kind == NodeKind::Call && !n->operands.empty() &&
      n->operands[0] && n->operands[0]->kind == NodeKind::Variable) {
    for (size_t i = 1; i < n->operands.size(); ++i)
      collectArrayLoads(n->operands[i], out, firstUse, lastUse, seen, stmtIndex,
                        false);
    return;
  }
  for (DAGNode* op : n->operands)
    collectArrayLoads(op, out, firstUse, lastUse, seen, stmtIndex, false);
}

void mergeWrites(LocationSet& dst, const LocationSet& src) {
  if (src.anything()) {
    dst.addUnknown();
    return;
  }
  for (const auto& loc : src.items()) dst.add(loc);
}

bool isAliasableWrite(const LocationSet& w, const AliasInfo& aliases) {
  if (w.anything()) return true;
  for (const auto& loc : w.items()) {
    if (loc.unknown || loc.root.empty()) return true;
    if (aliases.isAliasableRoot(loc.root)) return true;
  }
  return false;
}

void collectDeclNames(const StmtIR* stmt, std::unordered_set<std::string>& out) {
  if (!stmt) return;
  if (stmt->kind == StmtIRKind::VarDecl) {
    const auto* d = static_cast<const VarDeclIR*>(stmt);
    if (!d->name.empty()) out.insert(d->name);
  }
}

void processSegment(IRModule& module, BlockIR* block, std::size_t start,
                    std::size_t end, AliasInfo& aliases) {
  std::unordered_map<DAGNode*, int> firstUse;
  std::unordered_map<DAGNode*, int> lastUse;
  std::vector<DAGNode*> candidates;
  std::unordered_set<std::string> declared;
  LocationSet segWrites;
  int maxLastUse = -1;

  for (std::size_t i = start; i < end; ++i) {
    StmtIR* stmt = block->stmts[i].get();
    collectDeclNames(stmt, declared);
    const LocationSet w = aliases.writtenBy(stmt);
    mergeWrites(segWrites, w);
    const int stmtIndex = static_cast<int>(i - start);
    std::unordered_set<DAGNode*> stmtSeen;
    forEachExpr(
        stmt,
        [&](DAGNode*& e) {
          collectArrayLoads(e, candidates, firstUse, lastUse, stmtSeen,
                            stmtIndex, /*guarded=*/false);
        },
        /*includeLvalue=*/false);
    for (DAGNode* c : candidates) {
      auto it = lastUse.find(c);
      if (it != lastUse.end() && it->second > maxLastUse)
        maxLastUse = it->second;
    }
  }
  if (candidates.empty() || maxLastUse < 0) return;

  // A hoist is needed only when an aliasable write precedes some candidate
  // occurrence; later re-reads of the same node after the write benefit too.
  bool needHoist = false;
  for (std::size_t i = start; i < end; ++i) {
    const int stmtIndex = static_cast<int>(i - start);
    if (stmtIndex >= maxLastUse) break;
    if (isAliasableWrite(aliases.writtenBy(block->stmts[i].get()), aliases)) {
      needHoist = true;
      break;
    }
  }
  if (!needHoist) return;

  for (DAGNode* c : candidates) {
    if (!isReferentiallyTransparent(c) || hasObservableEffect(c)) return;
    std::unordered_set<std::string> reads;
    collectStableReadNames(c, reads);
    for (const std::string& name : reads) {
      if (declared.count(name)) return;
      if (aliases.writeAffectsRead(segWrites, name)) return;
    }
  }

  std::vector<std::unique_ptr<StmtIR>> decls;
  std::vector<std::pair<DAGNode*, DAGNode*>> replacements;
  for (DAGNode* c : candidates) {
    auto decl = std::make_unique<VarDeclIR>();
    decl->type = "auto";
    decl->aliasClass = AliasClass::PrivateLocal;
    decl->triviallyDeletable = true;
    decl->name = module.freshName("_load_" + std::to_string(c->id));
    decl->init = c;
    DAGNode* temp = module.getVar(decl->name);
    aliases.notePrivateRoot(decl->name);
    replacements.emplace_back(c, temp);
    decls.push_back(std::move(decl));
  }

  for (std::size_t i = start; i < end; ++i) {
    for (const auto& [from, to] : replacements)
      replaceRefsInStmt(module, block->stmts[i].get(), from, to);
  }

  block->stmts.insert(
      block->stmts.begin() + static_cast<std::ptrdiff_t>(start),
      std::make_move_iterator(decls.begin()),
      std::make_move_iterator(decls.end()));
}

void visitNested(IRModule& module, StmtIR* stmt, AliasInfo& aliases);

void visitBlock(IRModule& module, BlockIR* block, AliasInfo& aliases) {
  for (auto& stmt : block->stmts) visitNested(module, stmt.get(), aliases);

  std::vector<std::pair<std::size_t, std::size_t>> segments;
  std::size_t i = 0;
  while (i < block->stmts.size()) {
    if (!segmentEligible(block->stmts[i].get())) {
      ++i;
      continue;
    }
    std::size_t start = i;
    while (i < block->stmts.size() &&
           segmentEligible(block->stmts[i].get()))
      ++i;
    segments.emplace_back(start, i);
  }
  for (auto it = segments.rbegin(); it != segments.rend(); ++it)
    processSegment(module, block, it->first, it->second, aliases);
}

void visitNested(IRModule& module, StmtIR* stmt, AliasInfo& aliases) {
  if (!stmt) return;
  switch (stmt->kind) {
    case StmtIRKind::Block:
      visitBlock(module, static_cast<BlockIR*>(stmt), aliases);
      break;
    case StmtIRKind::ForLoop:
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

void ReadMaterializePass::run(IRModule& module) {
  if (_crossAliasable) return;
  if (!module.body || module.body->kind != StmtIRKind::Block) return;
  AliasInfo aliases = AliasInfo::build(module.body.get(), &module.funcSig,
                                       _crossAliasable);
  visitBlock(module, static_cast<BlockIR*>(module.body.get()), aliases);
}

}  // namespace cse
