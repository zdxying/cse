#include "ir_builder.h"

#include "../ir/location.h"

#include "../frontend/diagnostics.h"

namespace cse {

namespace {

// The last identifier of a type spelling, ignoring declaration specifiers and
// qualifiers: `const struct Pair` -> `Pair`, `ns::RealRef` -> `RealRef`.
std::string baseTypeName(const std::string& type) {
  std::string base;
  std::string cur;
  auto flush = [&]() {
    if (cur.empty()) return;
    static const char* kSkip[] = {"const",  "volatile", "static", "inline",
                                  "struct", "class",    "enum",   "typename",
                                  "std",    "signed",   "unsigned", "long",
                                  "short"};
    bool skip = false;
    for (const char* s : kSkip)
      if (cur == s) skip = true;
    if (!skip) base = cur;
    cur.clear();
  };
  for (char ch : type) {
    const unsigned char uc = static_cast<unsigned char>(ch);
    if (std::isalnum(uc) || ch == '_')
      cur.push_back(ch);
    else
      flush();
  }
  flush();
  return base;
}

// Strip `[N]` bounds so `double [8]` classifies its element.
std::string stripArrayBounds(std::string type) {
  const size_t lb = type.find('[');
  if (lb != std::string::npos) type.resize(lb);
  while (!type.empty() && type.back() == ' ') type.pop_back();
  return type;
}

// A slot the parser always fills in, and that this file used to dereference
// unconditionally. A null one is a bug in the parser, and `*nullptr` is undefined
// behaviour that no build reports -- the process reads whatever is at that
// address. Reject it with a position instead: the driver turns a CSEError into
// "the region is passed through unchanged", which is a diagnosable outcome.
const Stmt& requireStmt(const std::unique_ptr<Stmt>& stmt, const char* what,
                        SourceLoc loc) {
  if (!stmt)
    throw CSEError({"build", "CSE-BUILD-EMPTY-STMT", loc.line, loc.col,
                    std::string("empty statement slot: ") + what});
  return *stmt;
}

const Expr& requireExpr(const std::unique_ptr<Expr>& expr, const char* what,
                        SourceLoc loc) {
  if (!expr)
    throw CSEError({"build", "CSE-BUILD-EMPTY-EXPR", loc.line, loc.col,
                    std::string("empty expression slot: ") + what});
  return *expr;
}

// An assignment nested in a value position (`double y = (x += 1.0);`,
// `(x = a) * 2`, `for (...; ...; a[i] = v)`) has no IR node of its own. A plain
// `=` survived as an opaque BinaryOp only because the code generator happens to
// spell it; a compound `+=` lost its operator entirely and emitted `x + 1.0`,
// silently dropping the store, and a rule that duplicates an operand could
// duplicate the write. Reject the shape with a typed diagnostic: the driver
// passes the region through unchanged, so the store cannot be lost silently.
[[noreturn]] void rejectAssignmentExpr(const Expr& expr) {
  throw CSEError({"build", "CSE-BUILD-ASSIGN-EXPR", expr.loc.line,
                  expr.loc.col,
                  "assignment expression in a value position is not modelled "
                  "(the store would be lost or duplicated)"});
}

}  // namespace

IRBuilder::IRBuilder(IRModule* module, const CSEConfig& config)
    : _module(module), _config(config) {}

// ===== Effect / scope analysis =====

AliasClass IRBuilder::classifyType(const std::string& type) const {
  AliasClass c = classifyDeclaredType(type);
  if (c != AliasClass::Unknown) return c;
  // A project can declare a by-value class type (FreeLB's Vector is
  // one); its components are private storage, not caller aliases.
  if (_config.isVectorType && _config.isVectorType(type))
    return AliasClass::PrivateLocal;
  // Follow aliases to a spelling that classifies, then fall back to the
  // frontend's known value-type names. A cycle or an unresolvable name stays
  // Unknown, which every consumer treats conservatively.
  // A qualified or template spelling cannot be resolved by a flat name map:
  // `B::Same` must not pick up `A::Same`, and `R<double>` may be an alias
  // template for a reference. Only a bare identifier is looked up.
  if (type.find("::") != std::string::npos ||
      type.find('<') != std::string::npos)
    return AliasClass::Unknown;
  std::string spelling = type;
  for (int depth = 0; depth < 16; ++depth) {
    const std::string base = baseTypeName(spelling);
    if (base.empty()) break;
    auto it = _config.typeAliases.find(base);
    if (it != _config.typeAliases.end()) {
      spelling = it->second;
      c = classifyDeclaredType(spelling);
      if (c != AliasClass::Unknown) return c;
      continue;
    }
    if (_config.valueTypeNames.count(base)) return AliasClass::PrivateLocal;
    break;
  }
  return AliasClass::Unknown;
}

bool IRBuilder::isTriviallyDeletableType(const std::string& type) const {
  // Builtin scalar/pointer spellings and arrays of a builtin value are trivial;
  // alias chains resolve through typeAliases, but valueTypeNames/vectors and
  // qualified/template/unknown spellings are not.
  std::string spelling = stripArrayBounds(type);
  for (int depth = 0; depth < 16; ++depth) {
    const AliasClass c = classifyDeclaredType(spelling);
    if (c == AliasClass::PrivateLocal || c == AliasClass::Pointer) return true;
    if (c == AliasClass::Reference) return false;
    if (c == AliasClass::Array) {
      const std::string elem = stripArrayBounds(spelling);
      if (elem.empty() || elem == spelling) return false;
      spelling = elem;
      continue;
    }
    if (c != AliasClass::Unknown) return false;  // Global/NoAlias
    if (spelling.find("::") != std::string::npos ||
        spelling.find('<') != std::string::npos)
      return false;
    const std::string base = baseTypeName(spelling);
    if (base.empty()) return false;
    auto it = _config.typeAliases.find(base);
    if (it != _config.typeAliases.end()) {
      spelling = it->second;
      continue;
    }
    if (_config.valueTypeNames.count(base)) return false;
    return false;
  }
  return false;
}

void IRBuilder::prescanFunction(const FunctionDef& func) {
  _declared.clear();
  _pointerParams.clear();
  _written.clear();
  _passedToCall.clear();
  _sourceNames.clear();

  for (const auto& p : func.params) {
    _declared.insert(p.name);
    // `*`, `[` and `&` alike: a reference parameter is just as aliasable as a
    // pointer one. `const T&` promises only that the referent is not written
    // *through this reference*; another reference to the same object may still
    // write it (`f(x, x)` with `f(const V& v, V& w)`), so a load through it must
    // not be shared across that write. Reading only `*`/`[` here left the
    // reference case outside the rule. `classifyDeclaredType` (location.h) owns
    // the "does this type name an aliasable root?" test.
    if (classifyType(p.type) != AliasClass::PrivateLocal)
      _pointerParams.insert(p.name);
  }

  if (func.body) prescanStmt(*func.body);
}

void IRBuilder::prescanStmt(const Stmt& stmt) {
  switch (stmt.kind) {
    case StmtKind::Block:
      for (const auto& s : stmt.stmts) prescanStmt(*s);
      break;
    case StmtKind::Assignment:
      _sourceNames.insert(stmt.varName);
      _written.insert(stmt.varName);
      if (stmt.rhs) prescanExpr(*stmt.rhs);
      break;
    case StmtKind::VarDecl:
      _sourceNames.insert(stmt.varName);
      _declared.insert(stmt.varName);
      if (classifyType(stmt.varType) != AliasClass::PrivateLocal)
        _pointerParams.insert(stmt.varName);
      if (stmt.init) prescanExpr(*stmt.init);
      break;
    case StmtKind::ExprStmt:
      if (stmt.expr) prescanExpr(*stmt.expr);
      break;
    case StmtKind::Return:
      if (stmt.retExpr) prescanExpr(*stmt.retExpr);
      break;
    case StmtKind::ForLoop:
      if (stmt.forInit) prescanStmt(*stmt.forInit);
      if (stmt.forCond) prescanExpr(*stmt.forCond);
      if (stmt.forUpdate) prescanExpr(*stmt.forUpdate);
      if (stmt.forBody) prescanStmt(*stmt.forBody);
      break;
    case StmtKind::IfElse:
      if (stmt.ifCond) prescanExpr(*stmt.ifCond);
      if (stmt.ifThen) prescanStmt(*stmt.ifThen);
      if (stmt.ifElse) prescanStmt(*stmt.ifElse);
      break;
  }
}

namespace {
void collectVars(const Expr& e, std::unordered_set<std::string>& out) {
  if (e.kind == ExprKind::Variable) out.insert(e.name);
  if (e.base) collectVars(*e.base, out);
  if (e.lhs) collectVars(*e.lhs, out);
  if (e.rhs) collectVars(*e.rhs, out);
  if (e.operand) collectVars(*e.operand, out);
  if (e.cond) collectVars(*e.cond, out);
  if (e.trueExpr) collectVars(*e.trueExpr, out);
  if (e.falseExpr) collectVars(*e.falseExpr, out);
  for (const auto& i : e.indices)
    if (i) collectVars(*i, out);
  for (const auto& a : e.callArgs)
    if (a) collectVars(*a, out);
}
}  // namespace

void IRBuilder::prescanExpr(const Expr& expr) {
  switch (expr.kind) {
    case ExprKind::Number:
      break;
    case ExprKind::Variable:
      _sourceNames.insert(expr.name);
      break;
    case ExprKind::BinaryOp: {
      // Assignment to an lvalue.
      if (expr.op == '=' && expr.lhs) {
        std::string r = rootName(*expr.lhs);
        if (!r.empty()) _written.insert(r);
        if (expr.lhs->kind == ExprKind::Variable) _written.insert(expr.lhs->name);
      }
      if (expr.lhs) prescanExpr(*expr.lhs);
      if (expr.rhs) prescanExpr(*expr.rhs);
      break;
    }
    case ExprKind::UnaryOp:
    case ExprKind::PostfixOp:
      // `++`/`--` writes the *root* of its operand, whether that is a bare
      // variable or an element/member (`a[i]++`, `s.f++`). Recording only a
      // Variable left the root "read-only", so loads through it stayed
      // shareable across the update.
      if (expr.name == "++" || expr.name == "--") {
        const std::string root = expr.operand ? rootName(*expr.operand) : "";
        if (!root.empty()) _written.insert(root);
      }
      if (expr.operand) prescanExpr(*expr.operand);
      break;
    case ExprKind::ArrayAccess:
      if (expr.base) prescanExpr(*expr.base);
      for (const auto& i : expr.indices)
        if (i) prescanExpr(*i);
      break;
    case ExprKind::MemberAccess:
    case ExprKind::ArrowAccess:
      if (expr.base) prescanExpr(*expr.base);
      break;
    case ExprKind::Call: {
      if (expr.base) prescanExpr(*expr.base);
      for (const auto& a : expr.callArgs) {
        if (!a) continue;
        collectVars(*a, _passedToCall);
        prescanExpr(*a);
      }
      break;
    }
    case ExprKind::Ternary:
      if (expr.cond) prescanExpr(*expr.cond);
      if (expr.trueExpr) prescanExpr(*expr.trueExpr);
      if (expr.falseExpr) prescanExpr(*expr.falseExpr);
      break;
    case ExprKind::Cast:
      if (expr.operand) prescanExpr(*expr.operand);
      break;
  }
}

bool IRBuilder::isPureCallee(const std::string& callee, bool isMemberCall) const {
  if (callee.empty()) return false;
  std::string last = callee;
  auto q = last.rfind("::");
  if (q != std::string::npos) last = last.substr(q + 2);
  auto lt = last.find('<');
  if (lt != std::string::npos) last = last.substr(0, lt);

  // The builtin whitelist applies only to a *qualified* free call (`std::sqrt`,
  // `::fabs`). Without that restriction:
  //   * a member call `obj.sin(...)` carries only the method's bare name, so a
  //     user method called `sin`/`max`/`abs` is treated as a builtin;
  //   * a free call to a user `max(...)` is indistinguishable from `std::max`
  //     by bare name, and those are exactly the names users define; CSE then
  //     merges two calls with side effects into one.
  // A qualified name is safe: user code cannot add to `std`, so `std::max` is
  // the standard one. A bare `sqrt`/`max` is pure only when the hook says so.
  const bool qualified = callee.find("::") != std::string::npos;
  if (!isMemberCall && qualified) {
    static const char* kBuiltin[] = {
        "sin",   "cos",  "tan",   "asin",  "acos",  "atan",  "atan2",
        "exp",   "log",  "log2",  "log10", "sqrt",  "cbrt",  "pow",
        "fabs",  "abs",  "floor", "ceil",  "round", "trunc", "fmin",
        "fmax",  "min",  "max",   "hypot", "fmod",  "copysign"};
    for (const char* w : kBuiltin) {
      if (last == w) return true;
    }
  }
  if (_config.isPureFunction && _config.isPureFunction(callee)) return true;
  return false;
}

bool IRBuilder::isReadOnlyRoot(const std::string& name) const {
  if (name.empty()) return false;
  if (!_declared.count(name)) return false;  // unknown/global: be conservative
  if (_written.count(name)) return false;
  if (_passedToCall.count(name)) return false;
  // Pointer/array-like roots may be aliased by writes to other roots unless the
  // caller guarantees no aliasing.
  //
  // This deliberately includes `const T*` parameters. `const` only promises that
  // the pointee is not written *through this pointer*; it says nothing about
  // another pointer referring to the same object. `f(const double* p, double* q)`
  // called as `f(buf, buf)` would otherwise share `p[0]` across a store to
  // `q[0]`. `noAlias` is the opt-in that re-enables sharing here.
  if (_pointerParams.count(name) && !_config.noAlias) return false;
  return true;
}

std::string IRBuilder::rootName(const Expr& expr) const {
  switch (expr.kind) {
    case ExprKind::Variable:
      return expr.name;
    case ExprKind::ArrayAccess:
      return expr.base ? rootName(*expr.base) : "";
    case ExprKind::MemberAccess:
    case ExprKind::ArrowAccess:
      return expr.base ? rootName(*expr.base) : "";
    default:
      return "";
  }
}

// ===== Scope handling =====

void IRBuilder::pushScope() { _scopes.emplace_back(); }

void IRBuilder::popScope() {
  if (!_scopes.empty()) _scopes.pop_back();
}

std::string IRBuilder::declare(const std::string& name) {
  if (_scopes.empty()) pushScope();
  // Rename if the name is visible in an enclosing scope (shadowing), was
  // declared earlier in the function (a popped sibling scope -- `_seenNames`),
  // or is read but never declared by the region (`_externallyReferenced`).
  //
  // Variables are interned by name, so both cases would otherwise share one
  // node. Shadowing collapses two sibling `{ double t; }` blocks, and
  // ValueProp's flat defs map then applies one value to both. An external read:
  //
  //   double t = 5.0;
  //   //@cse
  //   double f(double a) { double s = t; double t = a; return s + t; }
  //
  // `f(2)` is 7 (5 + 2); without the rename it becomes `a + a` = 4.
  bool shadowed = _seenNames.count(name) != 0 ||
                  _externallyReferenced.count(name) != 0;
  for (const auto& s : _scopes) {
    if (s.count(name)) {
      shadowed = true;
      break;
    }
  }
  // `freshName` owns uniqueness: it checks the module's reserved set, which
  // includes every variable node and every name the builder has reserved, so a
  // generated name can never collide with a user identifier the pass has not
  // reached yet.
  std::string internal =
      shadowed ? _module->freshName(name + "__s") : name;
  if (!shadowed) _module->reserveName(name);
  _scopes.back()[name] = internal;
  _seenNames.insert(name);
  _seenNames.insert(internal);
  _module->getVar(internal);
  return internal;
}

std::string IRBuilder::resolve(const std::string& name) const {
  for (auto it = _scopes.rbegin(); it != _scopes.rend(); ++it) {
    auto f = it->find(name);
    if (f != it->end()) return f->second;
  }
  return name;
}

bool IRBuilder::isBound(const std::string& name) const {
  for (auto it = _scopes.rbegin(); it != _scopes.rend(); ++it)
    if (it->count(name)) return true;
  return false;
}

DAGNode* IRBuilder::varRef(const std::string& name) {
  const std::string resolved = resolve(name);
  // A name that no declaration in the region binds denotes storage declared
  // outside it (a global, or an enclosing function's local). Remember it, so a
  // later declaration of the same spelling is alpha-renamed instead of silently
  // sharing its node (see declare()).
  if (!isBound(name)) _externallyReferenced.insert(name);
  return _module->getVar(resolved);
}

int IRBuilder::typeLanes(const std::string& type) const {
  return _config.vectorLanes ? _config.vectorLanes(type) : 0;
}

// ===== Build =====

void IRBuilder::buildFunction(const FunctionDef& func) {
  _module->funcSig.returnType = func.returnType;
  _module->funcSig.name = func.name;
  for (const auto& p : func.params) {
    _module->funcSig.params.push_back({p.type, p.name, classifyType(p.type)});
  }

  prescanFunction(func);

  // Reserve every spelling the function mentions *before* any scope is built,
  // so `freshName(name + "__s")` can never hand out a name that a later read,
  // write or declaration in the same body spells differently. The old code
  // learned about an external name only when varRef() reached it, which is
  // after the shadowed declaration had already been renamed onto it.
  for (const std::string& name : _sourceNames) _module->reserveName(name);

  _scopes.clear();
  _seenNames.clear();
  _externallyReferenced.clear();
  _vectorVars.clear();
  _vecLocalComps.clear();
  _vecDim = _config.lowerVectors ? _config.vectorDim : 0;
  pushScope();  // parameter/base scope
  for (const auto& p : func.params) {
    _scopes.back()[p.name] = p.name;
    _seenNames.insert(p.name);
    _module->getVar(p.name)->vecDim = typeLanes(p.type);
    _module->setVarKind(p.name, numericKindOfType(p.type));
    if (_config.lowerVectors && _config.isVectorType &&
        _config.isVectorType(p.type)) {
      _vectorVars.insert(p.name);
    }
  }

  _module->body = buildStmt(requireStmt(func.body, "function body", func.loc));
}

std::unique_ptr<StmtIR> IRBuilder::buildStmt(const Stmt& stmt) {
  switch (stmt.kind) {
    case StmtKind::Block: {
      auto block = std::make_unique<BlockIR>();
      pushScope();
      for (const auto& s : stmt.stmts) {
        block->stmts.push_back(buildStmt(*s));
      }
      popScope();
      return block;
    }
    case StmtKind::ForLoop: {
      auto forIR = std::make_unique<ForLoopIR>();
      pushScope();
      if (stmt.forInit) forIR->init = buildStmt(*stmt.forInit);
      if (stmt.forCond) forIR->cond = buildExpr(*stmt.forCond);
      if (stmt.forUpdate) {
        // Try to parse update as simple: var++, var--, var+=expr, var=var+expr
        if (stmt.forUpdate->kind == ExprKind::PostfixOp) {
          forIR->updateOp = incDecOpCode(stmt.forUpdate->name);
          forIR->update = buildExpr(*stmt.forUpdate->operand);
        } else if (stmt.forUpdate->kind == ExprKind::BinaryOp && stmt.forUpdate->lhs &&
                   stmt.forUpdate->lhs->kind == ExprKind::Variable) {
          forIR->update = buildExpr(*stmt.forUpdate->lhs);
          forIR->updateOp = assignOpCode(stmt.forUpdate->op);
          if (stmt.forUpdate->rhs) {
            forIR->updateRhs = buildExpr(*stmt.forUpdate->rhs);
          }
        } else {
          forIR->update = buildExpr(*stmt.forUpdate);
        }
      }
      forIR->body = buildStmt(requireStmt(stmt.forBody, "loop body", stmt.loc));
      popScope();
      return forIR;
    }
    case StmtKind::IfElse: {
      auto ifIR = std::make_unique<IfElseIR>();
      ifIR->isConstexpr = stmt.isConstexpr;
      ifIR->cond = buildExpr(requireExpr(stmt.ifCond, "if condition", stmt.loc));
      ifIR->thenBranch =
          buildStmt(requireStmt(stmt.ifThen, "if branch", stmt.loc));
      if (stmt.ifElse) ifIR->elseBranch = buildStmt(*stmt.ifElse);
      return ifIR;
    }
    case StmtKind::VarDecl: {
      // Vector-typed local: lower to per-component scalar declarations.
      if (_config.lowerVectors && stmt.init) {
        VecValue v = buildValue(*stmt.init);
        if (v.vec) {
          auto block = std::make_unique<BlockIR>();
          std::vector<DAGNode*> compVars;
          for (size_t i = 0; i < v.comps.size(); ++i) {
            std::string internal =
                declare(stmt.varName + "_" + std::to_string(i));
            DAGNode* var = _module->getVar(internal);
            auto d = std::make_unique<VarDeclIR>();
            d->type = "T";
            // A lowered vector component is a private scalar of the enclosing
            // object, never another name for caller storage.
            d->aliasClass = AliasClass::PrivateLocal;
            d->triviallyDeletable = true;
            d->name = internal;
            d->init = v.comps[i];
            block->stmts.push_back(std::move(d));
            compVars.push_back(var);
          }
          _vecLocalComps[stmt.varName] = std::move(compVars);
          return block;
        }
      }
      auto decl = std::make_unique<VarDeclIR>();
      decl->type = stmt.varType;
      decl->arrayBounds = stmt.arrayBounds;
      if (stmt.init) decl->init = buildExpr(*stmt.init);
      // Declare after the initializer (initializer sees the outer binding).
      decl->aliasClass = classifyType(stmt.varType);
      decl->triviallyDeletable = isTriviallyDeletableType(stmt.varType);
      decl->name = declare(stmt.varName);
      _module->getVar(decl->name)->vecDim = typeLanes(stmt.varType);
      _module->setVarKind(decl->name, numericKindOfType(stmt.varType));
      return decl;
    }
    case StmtKind::Return: {
      auto ret = std::make_unique<ReturnIR>();
      if (stmt.retExpr) ret->value = buildExpr(*stmt.retExpr);
      return ret;
    }
    case StmtKind::Assignment: {
      // Vector assignment: lower to per-component assignments.
      if (_config.lowerVectors && stmt.rhs &&
          (_vectorVars.count(stmt.varName) ||
           _vecLocalComps.count(stmt.varName))) {
        VecValue v = buildValue(*stmt.rhs);
        if (v.vec) {
          auto block = std::make_unique<BlockIR>();
          auto lt = _vecLocalComps.find(stmt.varName);
          for (size_t i = 0; i < v.comps.size(); ++i) {
            if (lt != _vecLocalComps.end()) {
              auto assign = std::make_unique<AssignIR>();
              assign->target = lt->second[i]->name;
              assign->value = v.comps[i];
              block->stmts.push_back(std::move(assign));
            } else {
              DAGNode* base = varRef(stmt.varName);
              DAGNode* acc = _module->createArrayAccess(
                  base, _module->createConst(i, std::to_string(i)), false);
              auto assign = std::make_unique<AssignIR>();
              assign->targetExpr = acc;
              assign->value = v.comps[i];
              block->stmts.push_back(std::move(assign));
            }
          }
          return block;
        }
      }
      auto assign = std::make_unique<AssignIR>();
      // The target goes through resolve(), not varRef(), so a name the region
      // never binds would otherwise bypass the external-name registry: writing
      // `t = a;` before declaring a local `t` would leave the later
      // declaration interned onto the same node as the external store, and the
      // write would land on the local (see declare()). Register the unbound
      // spelling here, exactly as varRef() does for reads.
      if (!isBound(stmt.varName)) _externallyReferenced.insert(stmt.varName);
      assign->target = resolve(stmt.varName);
      if (stmt.rhs) assign->value = buildExpr(*stmt.rhs);
      return assign;
    }
    case StmtKind::ExprStmt: {
      // Element / member assignment (`a[i] = v;`, `p->f = v;`) is a statement
      // in its own right: it writes through its lvalue, so no pass may treat
      // the '=' or the lvalue as hoistable, and it owns two expressions -- the
      // lvalue (with its index arithmetic) and the stored value.
      if (stmt.expr && stmt.expr->kind == ExprKind::BinaryOp &&
          stmt.expr->isAssignment && stmt.expr->lhs &&
          stmt.expr->lhs->kind != ExprKind::Variable) {
        auto assign = std::make_unique<AssignIR>();
        assign->targetExpr = buildExpr(*stmt.expr->lhs);
        assign->value = buildExpr(*stmt.expr->rhs);
        // `a[i] += x` keeps its operator rather than becoming
        // `a[i] = a[i] + x`: the latter would evaluate a side-effecting lvalue
        // (e.g. `a[i++] += x`) twice.
        OpCode compound = assignOpCode(stmt.expr->op);
        if (compound != OpCode::Assign) assign->compoundOp = compound;
        return assign;
      }
      auto exprStmt = std::make_unique<ExprStmtIR>();
      if (stmt.expr) exprStmt->expr = buildExpr(*stmt.expr);
      return exprStmt;
    }
  }
  return nullptr;
}

DAGNode* IRBuilder::buildExpr(const Expr& expr) {
  if (expr.kind == ExprKind::BinaryOp && expr.isAssignment)
    rejectAssignmentExpr(expr);
  if (_config.lowerVectors) {
    VecValue v = buildValue(expr);
    if (!v.vec) return v.scalar;
    // Whole-vector context (e.g. `field = u_value`): fall back to the named
    // vector variable rather than a single component.
    std::string root = rootName(expr);
    if (!root.empty()) return varRef(root);
    return v.comps.empty() ? nullptr : v.comps[0];
  }
  switch (expr.kind) {
    case ExprKind::Number:
      return _module->createConst(expr.numVal, expr.numText);

    case ExprKind::Variable: {
      if (_config.resolveName) {
        if (DAGNode* c = _config.resolveName(*_module, expr.name)) return c;
      }
      return varRef(expr.name);
    }

    case ExprKind::BinaryOp:
      return buildBinaryOp(expr);

    case ExprKind::UnaryOp:
      return buildUnaryOp(expr);

    case ExprKind::ArrayAccess:
      return buildArrayAccess(expr);

    case ExprKind::MemberAccess: {
      DAGNode* base = buildExpr(*expr.base);
      std::string root = rootName(expr);
      bool shareable = isReadOnlyRoot(root);
      return _module->createMemberAccess(base, expr.memberName, shareable);
    }

    case ExprKind::ArrowAccess: {
      DAGNode* base = buildExpr(*expr.base);
      std::string root = rootName(expr);
      bool shareable = isReadOnlyRoot(root);
      return _module->createArrowAccess(base, expr.memberName, shareable);
    }

    case ExprKind::Call:
      return buildCall(expr);

    // Operands are built in a fixed order and passed in, rather than as
    // function arguments: argument evaluation order is unspecified, and node
    // ids -- which the extracted temporary names are derived from -- have to be
    // reproducible.
    case ExprKind::Ternary: {
      DAGNode* cond = buildExpr(*expr.cond);
      DAGNode* trueExpr = buildExpr(*expr.trueExpr);
      DAGNode* falseExpr = buildExpr(*expr.falseExpr);
      return _module->createTernary(cond, trueExpr, falseExpr);
    }

    case ExprKind::Cast: {
      DAGNode* operand = buildExpr(*expr.operand);
      return _module->createCast(expr.castType, operand);
    }

    case ExprKind::PostfixOp: {
      DAGNode* operand = buildExpr(*expr.operand);
      return _module->createPostIncDec(incDecOpCode(expr.name), operand);
    }
  }
  return nullptr;
}

IRBuilder::VecValue IRBuilder::makeScalar(DAGNode* n) {
  VecValue v;
  v.scalar = n;
  return v;
}

IRBuilder::VecValue IRBuilder::makeVector(std::vector<DAGNode*> comps) {
  VecValue v;
  v.vec = true;
  v.comps = std::move(comps);
  return v;
}

// Lower project vector types to component scalars. `vec*vec` is a dot product,
// `scalar*vec` / `vec*scalar` are componentwise, and `vec[i]` (constant i)
// selects a component. Calls classified by isVectorProducingCall are treated as
// vectors, so their components become `call[i]` nodes that a project pass can
// later fold to constants.
IRBuilder::VecValue IRBuilder::buildValue(const Expr& expr) {
  if (expr.kind == ExprKind::BinaryOp && expr.isAssignment)
    rejectAssignmentExpr(expr);
  switch (expr.kind) {
    case ExprKind::Number:
      return makeScalar(_module->createConst(expr.numVal, expr.numText));

    case ExprKind::Variable: {
      if (_config.resolveName) {
        if (DAGNode* c = _config.resolveName(*_module, expr.name))
          return makeScalar(c);
      }
      auto cb = _config.constBindings.find(expr.name);
      if (cb != _config.constBindings.end())
        return makeScalar(_module->createConst(cb->second));
      auto lt = _vecLocalComps.find(expr.name);
      if (lt != _vecLocalComps.end()) {
        VecValue v = makeVector(lt->second);
        return v;
      }
      if (_vectorVars.count(expr.name)) {
        DAGNode* base = varRef(expr.name);
        bool share = isReadOnlyRoot(expr.name);
        std::vector<DAGNode*> comps;
        for (int i = 0; i < _vecDim; ++i) {
          comps.push_back(_module->createArrayAccess(
              base, _module->createConst(i, std::to_string(i)), share));
        }
        VecValue v = makeVector(std::move(comps));
        v.base = base;
        return v;
      }
      return makeScalar(varRef(expr.name));
    }

    case ExprKind::BinaryOp:
      return valueBinary(expr);
    case ExprKind::UnaryOp:
      return valueUnary(expr);
    case ExprKind::ArrayAccess:
      return valueArray(expr);
    case ExprKind::Call:
      return valueCall(expr);

    case ExprKind::MemberAccess:
    case ExprKind::ArrowAccess: {
      std::string root = rootName(*expr.base);
      DAGNode* base =
          _vectorVars.count(root) ? varRef(root) : buildValue(*expr.base).scalar;
      bool share = isReadOnlyRoot(rootName(expr));
      if (expr.kind == ExprKind::MemberAccess)
        return makeScalar(_module->createMemberAccess(base, expr.memberName, share));
      return makeScalar(_module->createArrowAccess(base, expr.memberName, share));
    }

    case ExprKind::Cast: {
      DAGNode* op = buildValue(*expr.operand).scalar;
      return makeScalar(_module->createCast(expr.castType, op));
    }

    case ExprKind::Ternary: {
      DAGNode* cond = buildValue(*expr.cond).scalar;
      DAGNode* t = buildValue(*expr.trueExpr).scalar;
      DAGNode* f = buildValue(*expr.falseExpr).scalar;
      return makeScalar(_module->createTernary(cond, t, f));
    }

    case ExprKind::PostfixOp: {
      DAGNode* op = buildValue(*expr.operand).scalar;
      return makeScalar(_module->createPostIncDec(incDecOpCode(expr.name), op));
    }
  }
  return makeScalar(nullptr);
}

IRBuilder::VecValue IRBuilder::valueBinary(const Expr& expr) {
  VecValue a = buildValue(*expr.lhs);
  VecValue b = buildValue(*expr.rhs);
  const OpCode op = binaryOpCode(expr.op);

  auto scale = [&](VecValue& v, DAGNode* s, bool scalarOnLeft) {
    std::vector<DAGNode*> comps;
    for (auto* ci : v.comps) {
      comps.push_back(scalarOnLeft
                          ? _module->createBinaryOp(op, s, ci)
                          : _module->createBinaryOp(op, ci, s));
    }
    return makeVector(std::move(comps));
  };

  if (a.vec && b.vec) {
    if (op == OpCode::Mul) {  // dot product
      DAGNode* sum = nullptr;
      for (size_t i = 0; i < a.comps.size() && i < b.comps.size(); ++i) {
        DAGNode* p =
            _module->createBinaryOp(OpCode::Mul, a.comps[i], b.comps[i]);
        sum = sum ? _module->createBinaryOp(OpCode::Add, sum, p) : p;
      }
      return makeScalar(sum);
    }
    std::vector<DAGNode*> comps;
    for (size_t i = 0; i < a.comps.size() && i < b.comps.size(); ++i)
      comps.push_back(_module->createBinaryOp(op, a.comps[i], b.comps[i]));
    return makeVector(std::move(comps));
  }
  if (a.vec && !b.vec) return scale(a, b.scalar, false);
  if (!a.vec && b.vec) return scale(b, a.scalar, true);
  return makeScalar(_module->createBinaryOp(op, a.scalar, b.scalar));
}

IRBuilder::VecValue IRBuilder::valueUnary(const Expr& expr) {
  VecValue a = buildValue(*expr.operand);
  // `++` / `--` share a character with the sign they are not: they mean a
  // different operation, and they have a side effect. They have to be built as
  // such, not as a plain unary that gets patched afterwards.
  const bool incDec = (expr.name == "++" || expr.name == "--");
  if (a.vec) {
    std::vector<DAGNode*> comps;
    for (auto* ci : a.comps)
      comps.push_back(incDec ? _module->createPreIncDec(incDecOpCode(expr.name), ci)
                             : _module->createUnaryOp(unaryOpCode(expr.op), ci));
    return makeVector(std::move(comps));
  }
  return makeScalar(
      incDec ? _module->createPreIncDec(incDecOpCode(expr.name), a.scalar)
             : _module->createUnaryOp(unaryOpCode(expr.op), a.scalar));
}

IRBuilder::VecValue IRBuilder::valueArray(const Expr& expr) {
  VecValue base = buildValue(*expr.base);
  DAGNode* result = nullptr;
  if (base.vec) {
    if (expr.indices.size() == 1) {
      VecValue idx = buildValue(*expr.indices[0]);
      if (idx.scalar && idx.scalar->kind == NodeKind::Constant) {
        int i = static_cast<int>(idx.scalar->constVal);
        if (i >= 0 && i < static_cast<int>(base.comps.size()))
          return makeScalar(base.comps[i]);
      }
    }
    // Non-constant index into a vector expression: keep `base[idx]` verbatim.
    // A project pass may fold it later once the index becomes constant, and a
    // lowered vector local `v[i]` is resolved once `i` is constant.
    result = base.base;
    if (!result) result = varRef(rootName(*expr.base));
  } else {
    result = base.scalar;
  }
  if (!result) return makeScalar(nullptr);
  bool share = isReadOnlyRoot(rootName(expr));
  for (const auto& idx : expr.indices) {
    result = _module->createArrayAccess(result, buildValue(*idx).scalar, share);
  }
  return makeScalar(result);
}

IRBuilder::VecValue IRBuilder::valueCall(const Expr& expr) {
  std::string calleeText;
  if (expr.base) {
    if (expr.base->kind == ExprKind::Variable)
      calleeText = expr.base->name;
    else if (expr.base->kind == ExprKind::MemberAccess ||
             expr.base->kind == ExprKind::ArrowAccess)
      calleeText = expr.base->memberName;
  }
  bool isVecCall = _config.isVectorProducingCall &&
                   _config.isVectorProducingCall(calleeText);
  DAGNode* call = buildScalarCall(expr);
  if (isVecCall) {
    std::vector<DAGNode*> comps;
    for (int i = 0; i < _vecDim; ++i) {
      comps.push_back(_module->createArrayAccess(
          call, _module->createConst(i, std::to_string(i)), /*shareable=*/true));
    }
    VecValue v = makeVector(std::move(comps));
    v.base = call;
    return v;
  }
  return makeScalar(call);
}

DAGNode* IRBuilder::buildScalarCall(const Expr& expr) {
  DAGNode* callee = expr.base ? buildValue(*expr.base).scalar : nullptr;
  std::string calleeText;
  bool isMemberCall = false;
  if (expr.base) {
    if (expr.base->kind == ExprKind::Variable)
      calleeText = expr.base->name;
    else if (expr.base->kind == ExprKind::MemberAccess ||
             expr.base->kind == ExprKind::ArrowAccess) {
      calleeText = expr.base->memberName;
      isMemberCall = true;
    }
  }
  bool pure = isPureCallee(calleeText, isMemberCall);
  std::vector<DAGNode*> args;
  for (const auto& arg : expr.callArgs) args.push_back(buildValue(*arg).scalar);
  return _module->createCall(callee, args, pure);
}

DAGNode* IRBuilder::buildBinaryOp(const Expr& expr) {
  DAGNode* lhs = buildExpr(*expr.lhs);
  DAGNode* rhs = buildExpr(*expr.rhs);
  return _module->createBinaryOp(binaryOpCode(expr.op), lhs, rhs);
}

DAGNode* IRBuilder::buildUnaryOp(const Expr& expr) {
  DAGNode* operand = buildExpr(*expr.operand);
  // `++x` / `--x` have side effects: the operator spelling and the
  // not-shareable mark belong to the node from the start, because they are part
  // of its identity. Creating it as a plain unary and writing those two fields
  // afterwards is exactly how `-x` and `--x` came to share one node.
  if (expr.name == "++" || expr.name == "--")
    return _module->createPreIncDec(incDecOpCode(expr.name), operand);
  return _module->createUnaryOp(unaryOpCode(expr.op), operand);
}

DAGNode* IRBuilder::buildArrayAccess(const Expr& expr) {
  DAGNode* base = buildExpr(*expr.base);
  DAGNode* result = base;
  std::string root = rootName(expr);
  bool shareable = isReadOnlyRoot(root);
  for (const auto& idx : expr.indices) {
    DAGNode* index = buildExpr(*idx);
    result = _module->createArrayAccess(result, index, shareable);
  }
  return result;
}

DAGNode* IRBuilder::buildCall(const Expr& expr) {
  DAGNode* callee = buildExpr(*expr.base);
  std::string calleeText;
  bool isMemberCall = false;
  if (expr.base) {
    if (expr.base->kind == ExprKind::Variable) calleeText = expr.base->name;
    else if (expr.base->kind == ExprKind::MemberAccess ||
             expr.base->kind == ExprKind::ArrowAccess) {
      calleeText = expr.base->memberName;
      isMemberCall = true;
    }
  }
  bool pure = isPureCallee(calleeText, isMemberCall);
  std::vector<DAGNode*> args;
  for (const auto& arg : expr.callArgs) {
    args.push_back(buildExpr(*arg));
  }
  return _module->createCall(callee, args, pure);
}

}  // namespace cse
