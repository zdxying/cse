#include "loop_target_localize.h"

#include <cmath>
#include <cstddef>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../analysis/purity.h"
#include "../ir/alias_class.h"
#include "../ir/ir_module.h"
#include "../ir/ir_utils.h"
#include "../ir/location.h"
#include "../ir/statement.h"
#include "../ir/stmt_walk.h"

namespace cse {
namespace {

bool isSupportedOp(OpCode op) {
  return op == OpCode::Add || op == OpCode::Sub || op == OpCode::Mul ||
         op == OpCode::Div;
}

bool isConstInt(const DAGNode* n, long long& out) {
  if (!n || n->kind != NodeKind::Constant || !n->symbol.empty()) return false;
  constexpr double kLongLongLimit = 9223372036854775808.0;
  const double v = n->constVal;
  if (!std::isfinite(v) || v != std::trunc(v)) return false;
  if (v < -kLongLongLimit || v >= kLongLongLimit) return false;
  out = static_cast<long long>(v);
  return true;
}

std::string typeBaseName(const std::string& type) {
  std::string base;
  std::string cur;
  auto flush = [&]() {
    if (cur.empty()) return;
    static const char* kSkip[] = {"const",   "volatile", "static", "inline",
                                  "constexpr", "struct", "class", "enum",
                                  "typename", "std", "signed", "unsigned",
                                  "long", "short"};
    bool skip = false;
    for (const char* w : kSkip)
      if (cur == w) skip = true;
    if (!skip) base = cur;
    cur.clear();
  };
  for (char ch : type) {
    const unsigned char uc = static_cast<unsigned char>(ch);
    if (std::isalnum(uc) || ch == '_')
      cur.push_back(static_cast<char>(uc));
    else
      flush();
  }
  flush();
  return base;
}

std::string resolveAliasType(const CSEConfig& cfg, std::string type) {
  for (int depth = 0; depth < 16; ++depth) {
    const std::string base = typeBaseName(type);
    if (base.empty()) break;
    auto it = cfg.typeAliases.find(base);
    if (it == cfg.typeAliases.end()) break;
    type = it->second;
  }
  return type;
}

bool isWritableValueType(const CSEConfig& cfg, const std::string& type) {
  if (type.empty()) return false;
  const std::string resolved = resolveAliasType(cfg, type);
  const std::string value = declaredValueType(resolved);
  if (value.empty()) return false;
  if (classifyDeclaredType(value) == AliasClass::PrivateLocal) return true;
  const std::string base = typeBaseName(value);
  return !base.empty() && cfg.valueTypeNames.count(base) != 0;
}

struct TargetKey {
  std::string root;
  bool hasLane = false;
  long long lane = 0;

  bool operator==(const TargetKey& other) const {
    return root == other.root && hasLane == other.hasLane && lane == other.lane;
  }
  bool operator<(const TargetKey& other) const {
    if (root != other.root) return root < other.root;
    if (hasLane != other.hasLane) return hasLane < other.hasLane;
    return lane < other.lane;
  }
};

bool matchTargetRead(const DAGNode* n, const TargetKey& key) {
  if (!n) return false;
  if (!key.hasLane)
    return n->kind == NodeKind::Variable && n->name == key.root;
  if (n->kind != NodeKind::ArrayAccess || n->operands.size() != 2)
    return false;
  const DAGNode* base = n->operands[0];
  if (!base || base->kind != NodeKind::Variable || base->name != key.root)
    return false;
  long long lane = 0;
  return isConstInt(n->operands[1], lane) && lane == key.lane;
}

using KeyMap = std::map<std::string, std::vector<TargetKey>>;

bool keyListHas(const std::vector<TargetKey>& keys, const TargetKey& key) {
  for (const auto& k : keys)
    if (k == key) return true;
  return false;
}

// Walk an expression and verify every read of a candidate root is either the
// exact `allowed` target read, or absent. `matched` records a permitted target
// read occurrence.
bool checkTargetReads(DAGNode* n, const KeyMap& keys, const TargetKey* allowed,
                      bool& matched) {
  if (!n) return true;
  if (n->kind == NodeKind::Variable) {
    auto it = keys.find(n->name);
    if (it == keys.end()) return true;
    if (allowed && !allowed->hasLane && allowed->root == n->name) {
      matched = true;
      return true;
    }
    return false;
  }
  if (n->kind == NodeKind::ArrayAccess && n->operands.size() == 2 &&
      n->operands[0] && n->operands[0]->kind == NodeKind::Variable &&
      keys.count(n->operands[0]->name)) {
    const std::string& root = n->operands[0]->name;
    long long lane = 0;
    if (!isConstInt(n->operands[1], lane)) return false;
    TargetKey key{root, true, lane};
    if (!keyListHas(keys.at(root), key)) return false;
    if (!allowed || !allowed->hasLane || !(*allowed == key)) return false;
    matched = true;
    // The lane index itself must not read any candidate target.
    return checkTargetReads(n->operands[1], keys, nullptr, matched);
  }
  if (n->kind == NodeKind::Call && !n->operands.empty() &&
      n->operands[0] && n->operands[0]->kind == NodeKind::Variable) {
    // A bare variable callee is a function name, not a storage read.
    for (size_t i = 1; i < n->operands.size(); ++i)
      if (!checkTargetReads(n->operands[i], keys, allowed, matched))
        return false;
    return true;
  }
  for (DAGNode* op : n->operands)
    if (!checkTargetReads(op, keys, allowed, matched)) return false;
  return true;
}

DAGNode* replaceTargetReads(IRModule& module, DAGNode* n, const TargetKey& key,
                            DAGNode* temp, bool& changed) {
  if (!n) return n;
  if (matchTargetRead(n, key)) {
    changed = true;
    return temp;
  }
  if (n->kind == NodeKind::Variable || n->kind == NodeKind::Constant)
    return n;
  std::vector<DAGNode*> ops;
  ops.reserve(n->operands.size());
  for (size_t i = 0; i < n->operands.size(); ++i) {
    if (n->kind == NodeKind::Call && i == 0 &&
        n->operands[i] && n->operands[i]->kind == NodeKind::Variable) {
      ops.push_back(n->operands[i]);
      continue;
    }
    ops.push_back(replaceTargetReads(module, n->operands[i], key, temp,
                                     changed));
  }
  return changed ? rebuildWithOperands(module, n, ops) : n;
}

struct Candidate {
  TargetKey key;
  std::string type;
  std::string tempName;
  DAGNode* tempVar = nullptr;
  std::vector<AssignIR*> updates;
};

struct UpdateInfo {
  AssignIR* assign = nullptr;
  TargetKey key;
};

bool checkOtherWriteSet(const LocationSet& written, const KeyMap& keys,
                        const AliasInfo& aliases) {
  if (written.anything()) return false;
  for (const auto& loc : written.items()) {
    if (loc.unknown || loc.root.empty()) return false;
    if (keys.count(loc.root)) return false;
    if (aliases.isAliasableRoot(loc.root) && !aliases.isParamRoot(loc.root))
      return false;
  }
  return true;
}

bool isPrivateWrite(const LocationSet& written, const AliasInfo& aliases) {
  if (written.anything()) return false;
  for (const auto& loc : written.items()) {
    if (loc.unknown || loc.root.empty()) return false;
    if (aliases.isAliasableRoot(loc.root)) return false;
  }
  return true;
}

bool collectBodyItems(StmtIR* stmt, std::vector<AssignIR*>& assigns,
                      std::vector<VarDeclIR*>& decls) {
  if (!stmt) return false;
  switch (stmt->kind) {
    case StmtIRKind::Block: {
      auto* b = static_cast<BlockIR*>(stmt);
      for (const auto& sub : b->stmts)
        if (!collectBodyItems(sub.get(), assigns, decls)) return false;
      return true;
    }
    case StmtIRKind::Assign:
      assigns.push_back(static_cast<AssignIR*>(stmt));
      return true;
    case StmtIRKind::VarDecl:
      decls.push_back(static_cast<VarDeclIR*>(stmt));
      return true;
    case StmtIRKind::ExprStmt:
    case StmtIRKind::ForLoop:
    case StmtIRKind::IfElse:
    case StmtIRKind::Return:
      return false;
  }
  return false;
}

bool analyzeAndLocalizeLoop(IRModule& module, BlockIR* block, std::size_t index,
                            AliasInfo& aliases, const CSEConfig& cfg) {
  auto* loop = static_cast<ForLoopIR*>(block->stmts[index].get());
  if (!loop || !loop->body) return false;

  std::vector<Candidate> candidates;
  std::vector<UpdateInfo> updates;
  std::unordered_map<AssignIR*, size_t> updateForAssign;

  auto candidateIndex = [&](const TargetKey& key) -> size_t {
    for (size_t i = 0; i < candidates.size(); ++i)
      if (candidates[i].key == key) return i;
    return candidates.size();
  };

  // First walk the body: only direct assignments and private declarations are
  // allowed (lowered vector declarations/assignments arrive as nested Blocks),
  // and every aliasable target must be a supported self-update.
  std::vector<AssignIR*> bodyAssigns;
  std::vector<VarDeclIR*> bodyDecls;
  if (!collectBodyItems(loop->body.get(), bodyAssigns, bodyDecls)) return false;
  for (VarDeclIR* d : bodyDecls) {
    if (!d || d->aliasClass != AliasClass::PrivateLocal) return false;
    if (hasObservableEffect(d->init)) return false;
  }
  for (AssignIR* a : bodyAssigns) {
    if (!a || !a->hasExactlyOneTarget() || !a->value) return false;
    if (hasObservableEffect(a->value)) return false;

    TargetKey key;
    if (!a->target.empty()) {
      key.root = a->target;
      key.hasLane = false;
    } else {
      DAGNode* te = a->targetExpr;
      if (!te || te->kind != NodeKind::ArrayAccess ||
          te->operands.size() != 2 || !te->operands[0] ||
          te->operands[0]->kind != NodeKind::Variable)
        return false;
      long long lane = 0;
      if (!isConstInt(te->operands[1], lane) || lane < 0) return false;
      key.root = te->operands[0]->name;
      key.hasLane = true;
      key.lane = lane;
    }

    if (!aliases.isParamRoot(key.root)) {
      if (aliases.isAliasableRoot(key.root)) return false;
      if (hasObservableEffect(a->targetExpr)) return false;
      continue;
    }
    if (a->compoundOp != OpCode::None && !isSupportedOp(a->compoundOp))
      return false;
    const size_t ci = candidateIndex(key);
    if (ci == candidates.size()) {
      Candidate c;
      c.key = key;
      candidates.push_back(std::move(c));
    }
    candidates[ci].updates.push_back(a);
    updates.push_back(UpdateInfo{a, key});
    updateForAssign[a] = updates.size() - 1;
  }

  if (candidates.empty()) return false;

  std::map<std::string, std::string> paramTypes;
  for (const auto& p : module.funcSig.params)
    if (!p.name.empty()) paramTypes[p.name] = p.type;

  KeyMap keys;
  for (auto& c : candidates) keys[c.key.root].push_back(c.key);
  for (auto& c : candidates) {
    auto it = paramTypes.find(c.key.root);
    if (it == paramTypes.end()) return false;
    const std::string resolved = resolveAliasType(cfg, it->second);
    c.type = cfg.valueTypeOf ? cfg.valueTypeOf(resolved) : std::string();
    if (c.type.empty()) c.type = declaredValueType(resolved);
    if (!isWritableValueType(cfg, c.type)) return false;
  }

  // Loop header conditions/update/init must not touch a candidate target or
  // have an observable effect.
  if (loop->init) {
    if (loop->init->kind != StmtIRKind::VarDecl) return false;
    auto* d = static_cast<VarDeclIR*>(loop->init.get());
    if (d->aliasClass != AliasClass::PrivateLocal || hasObservableEffect(d->init))
      return false;
    bool matched = false;
    if (!checkTargetReads(d->init, keys, nullptr, matched)) return false;
    if (!isPrivateWrite(aliases.writtenBy(loop->init.get()), aliases))
      return false;
  }
  auto validateHeaderExpr = [&](DAGNode* e, bool allowIncDec) {
    if (!e) return true;
    if (e->kind == NodeKind::Call && !e->pure) return false;
    if (e->kind == NodeKind::BinaryOp && e->op == OpCode::Assign)
      return false;
    if (!allowIncDec && hasObservableEffect(e)) return false;
    bool matched = false;
    if (!checkTargetReads(e, keys, nullptr, matched)) return false;
    LocationSet w;
    collectWriteLocations(e, w);
    return checkOtherWriteSet(w, keys, aliases);
  };
  if (!validateHeaderExpr(loop->cond, /*allowIncDec=*/false) ||
      !validateHeaderExpr(loop->update, /*allowIncDec=*/true) ||
      !validateHeaderExpr(loop->updateRhs, /*allowIncDec=*/false))
    return false;
  if (loop->updateOp != OpCode::None && loop->update) {
    LocationSet w;
    w.add(locationOf(loop->update));
    if (!checkOtherWriteSet(w, keys, aliases)) return false;
  }

  // Validate every target read and the RHS of each candidate update.
  for (VarDeclIR* d : bodyDecls) {
    bool matched = false;
    if (!checkTargetReads(d->init, keys, nullptr, matched)) return false;
  }
  for (AssignIR* a : bodyAssigns) {
    auto uit = updateForAssign.find(a);
    if (uit == updateForAssign.end()) {
      // A private-local assignment.
      bool matched = false;
      if (a->targetExpr) {
        if (a->targetExpr->kind == NodeKind::ArrayAccess) {
          for (size_t i = 1; i < a->targetExpr->operands.size(); ++i)
            if (!checkTargetReads(a->targetExpr->operands[i], keys, nullptr,
                                  matched))
              return false;
        } else if (!checkTargetReads(a->targetExpr, keys, nullptr, matched)) {
          return false;
        }
      }
      if (!checkTargetReads(a->value, keys, nullptr, matched)) return false;
      continue;
    }
    const UpdateInfo& ui = updates[uit->second];
    const TargetKey& key = ui.key;
    if (key.hasLane) {
      if (!matchTargetRead(a->targetExpr, key)) return false;
      bool matchedIndex = false;
      if (!checkTargetReads(a->targetExpr->operands[1], keys, nullptr,
                            matchedIndex))
        return false;
    }
    bool matched = false;
    if (!checkTargetReads(a->value, keys, &key, matched)) return false;
    if (a->compoundOp == OpCode::None && !matched) return false;
  }

  // Reads of anything that may alias the target writes must not exist inside
  // the loop.
  LocationSet targetWrites;
  for (const auto& c : candidates)
    targetWrites.addRoot(c.key.root,
                         c.key.hasLane ? AccessKind::Indexed : AccessKind::Direct);
  std::unordered_set<std::string> readNames;
  forEachExprDeep(loop, [&](DAGNode*& e) { collectStableReadNames(e, readNames); });
  for (const std::string& name : readNames) {
    if (keys.count(name)) continue;
    if (aliases.writeAffectsRead(targetWrites, name)) return false;
  }

  // Writes other than the candidate updates must be to private locals or to
  // distinct parameters under noAlias; wildcard/aliasable non-parameter writes
  // could observe the localized target.
  for (AssignIR* a : bodyAssigns) {
    if (updateForAssign.count(a)) continue;
    if (!checkOtherWriteSet(aliases.writtenBy(a), keys, aliases))
      return false;
  }

  // Build the private accumulators and insert them before the loop.
  std::vector<std::unique_ptr<StmtIR>> decls;
  for (auto& c : candidates) {
    std::string base = "_acc_" + c.key.root;
    if (c.key.hasLane) base += "_" + std::to_string(c.key.lane);
    c.tempName = module.freshName(base);
    auto decl = std::make_unique<VarDeclIR>();
    decl->type = c.type;
    decl->aliasClass = AliasClass::PrivateLocal;
    decl->triviallyDeletable = true;
    decl->name = c.tempName;
    if (c.key.hasLane) {
      decl->init = module.createArrayAccess(
          module.getVar(c.key.root),
          module.createConst(static_cast<double>(c.key.lane),
                             std::to_string(c.key.lane)),
          false);
    } else {
      decl->init = module.getVar(c.key.root);
    }
    c.tempVar = module.getVar(c.tempName);
    aliases.notePrivateRoot(c.tempName);
    decls.push_back(std::move(decl));
  }

  for (auto& c : candidates) {
    for (AssignIR* a : c.updates) {
      bool changed = false;
      a->value = replaceTargetReads(module, a->value, c.key, c.tempVar, changed);
      a->target = c.tempName;
      a->targetExpr = nullptr;
    }
  }

  std::vector<std::unique_ptr<StmtIR>> storebacks;
  for (auto& c : candidates) {
    auto a = std::make_unique<AssignIR>();
    if (c.key.hasLane) {
      a->targetExpr = module.createArrayAccess(
          module.getVar(c.key.root),
          module.createConst(static_cast<double>(c.key.lane),
                             std::to_string(c.key.lane)),
          false);
    } else {
      a->target = c.key.root;
    }
    a->value = c.tempVar;
    storebacks.push_back(std::move(a));
  }

  const std::size_t declCount = decls.size();
  block->stmts.insert(
      block->stmts.begin() + static_cast<std::ptrdiff_t>(index),
      std::make_move_iterator(decls.begin()), std::make_move_iterator(decls.end()));
  const std::size_t loopIndex = index + declCount;
  block->stmts.insert(
      block->stmts.begin() + static_cast<std::ptrdiff_t>(loopIndex + 1),
      std::make_move_iterator(storebacks.begin()),
      std::make_move_iterator(storebacks.end()));
  return true;
}

void visitNested(IRModule& module, StmtIR* stmt, AliasInfo& aliases,
                 const CSEConfig& cfg);

void visitBlock(IRModule& module, BlockIR* block, AliasInfo& aliases,
                const CSEConfig& cfg) {
  for (auto& stmt : block->stmts)
    visitNested(module, stmt.get(), aliases, cfg);
  for (std::size_t i = block->stmts.size(); i-- > 0;) {
    if (block->stmts[i]->kind != StmtIRKind::ForLoop) continue;
    analyzeAndLocalizeLoop(module, block, i, aliases, cfg);
  }
}

void visitNested(IRModule& module, StmtIR* stmt, AliasInfo& aliases,
                 const CSEConfig& cfg) {
  if (!stmt) return;
  switch (stmt->kind) {
    case StmtIRKind::Block:
      visitBlock(module, static_cast<BlockIR*>(stmt), aliases, cfg);
      break;
    case StmtIRKind::ForLoop:
      visitNested(module, static_cast<ForLoopIR*>(stmt)->body.get(), aliases, cfg);
      break;
    case StmtIRKind::IfElse: {
      auto* ie = static_cast<IfElseIR*>(stmt);
      visitNested(module, ie->thenBranch.get(), aliases, cfg);
      visitNested(module, ie->elseBranch.get(), aliases, cfg);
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

void LoopTargetLocalizePass::run(IRModule& module) {
  if (_crossAliasable) return;
  if (!module.body || module.body->kind != StmtIRKind::Block) return;
  AliasInfo aliases = AliasInfo::build(module.body.get(), &module.funcSig,
                                       _crossAliasable);
  visitBlock(module, static_cast<BlockIR*>(module.body.get()), aliases, _config);
}

}  // namespace cse
