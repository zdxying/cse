#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../frontend/ast.h"
#include "../config/cse_config.h"
#include "../ir/ir_module.h"

namespace cse {

// AST → IR transformation.
// Converts frontend AST (Expr/Stmt) into DAG-based IR (DAGNode/StmtIR).
// This is the bridge between frontend and IR.
//
// The builder is effect-aware: a pre-scan of the function AST determines which
// locations are read-only, so that loads are only deduplicated when it is
// semantically safe; call purity is decided per callee (isPureCallee). It also
// resolves lexical scopes and alpha-renames shadowed variables.
class IRBuilder {
 public:
  explicit IRBuilder(IRModule* module, const CSEConfig& config = CSEConfig());

  // Build IR from a function AST
  void buildFunction(const FunctionDef& func);

  // Build a statement
  std::unique_ptr<StmtIR> buildStmt(const Stmt& stmt);

  // Build an expression (returns DAG node)
  DAGNode* buildExpr(const Expr& expr);

 private:
  // A value is either a scalar or a fixed-size vector of scalar components
  // (used to lower project vector types, see CSEConfig::lowerVectors).
  struct VecValue {
    bool vec = false;
    DAGNode* scalar = nullptr;
    std::vector<DAGNode*> comps;
    DAGNode* base = nullptr;  // underlying indexable node (var / c(k) call)
  };
  VecValue buildValue(const Expr& expr);
  VecValue valueBinary(const Expr& expr);
  VecValue valueUnary(const Expr& expr);
  VecValue valueCall(const Expr& expr);
  VecValue valueArray(const Expr& expr);
  DAGNode* buildScalarCall(const Expr& expr);
  static VecValue makeScalar(DAGNode* n);
  static VecValue makeVector(std::vector<DAGNode*> comps);

  // Expression builders
  DAGNode* buildBinaryOp(const Expr& expr);
  DAGNode* buildUnaryOp(const Expr& expr);
  DAGNode* buildArrayAccess(const Expr& expr);
  DAGNode* buildCall(const Expr& expr);

  // ---- Effect / scope analysis ----
  void prescanStmt(const Stmt& stmt);
  void prescanExpr(const Expr& expr);
  void prescanFunction(const FunctionDef& func);

  // Is a call to `callee` referentially transparent? `isMemberCall` distinguishes
  // `obj.m(...)` from `m(...)`: the builtin math whitelist matches on the bare
  // name, so it may only be consulted for a *qualified free* call -- otherwise
  // a user method named `sin`/`max` would be treated as pure.
  bool isPureCallee(const std::string& callee, bool isMemberCall) const;
  bool isReadOnlyRoot(const std::string& name) const;
  std::string rootName(const Expr& expr) const;

  // ---- Scope handling (alpha-renaming) ----
  void pushScope();
  void popScope();
  std::string declare(const std::string& name);
  std::string resolve(const std::string& name) const;
  bool isBound(const std::string& name) const;
  DAGNode* varRef(const std::string& name);

  // Lane count (0/1 = scalar) for a declared type, via
  // CSEConfig::vectorLanes. Used to tag variable nodes for the cost model.
  int typeLanes(const std::string& type) const;

  // Resolve a declared type to its alias class. The spelling is consulted
  // first, then `CSEConfig::isVectorType` (PrivateLocal); a bare unknown name
  // is resolved through `typeAliases`/`valueTypeNames`, and anything still
  // unresolved is `AliasClass::Unknown` (conservative).
  AliasClass classifyType(const std::string& type) const;

  // A local project vector declaration (`Vector<T,N> u{};`). Recognised from
  // the declared type, not from the initializer, so an empty / scalar
  // initializer still lowers to one scalar local per lane. Reference, pointer
  // and array spellings are excluded: they name other storage, not a private
  // value object.
  bool isVectorDeclType(const std::string& type) const;
  int vectorDeclLanes(const std::string& type) const;

  // One scope's lowered-local bindings. A scalar declaration is recorded too,
  // so an inner `double u;` shadows an outer vector `u` (or a vector
  // parameter) instead of being read as that vector.
  struct VecLocalBinding {
    bool isVector = false;
    std::vector<DAGNode*> comps;
  };
  const VecLocalBinding* findLocalVectorBinding(const std::string& name) const;
  void bindLocalVector(const std::string& name, bool isVector,
                       std::vector<DAGNode*> comps = {});

  // True when duplicating this expression (per-lane lvalue/index) cannot change
  // its side effects. Reads through a pure project accessor are allowed; calls
  // must be classified pure by the same rules as the builder.
  bool isDuplicableExpr(const Expr& expr) const;

  // Select one lane of a lowered vector by a runtime index (`u[k]`).
  DAGNode* selectVectorComponent(const std::vector<DAGNode*>& comps,
                                 DAGNode* index) const;

  // True for builtin scalar/pointer/array spellings (through typeAliases),
  // false for valueTypeNames/vectors, references and unresolved spellings.
  bool isTriviallyDeletableType(const std::string& type) const;

  IRModule* _module;
  CSEConfig _config;

  // Pre-scan results
  std::unordered_set<std::string> _declared;
  std::unordered_set<std::string> _pointerParams;
  std::unordered_set<std::string> _written;
  std::unordered_set<std::string> _passedToCall;

  // Scope stack: original name → internal (unique) name
  std::vector<std::unordered_map<std::string, std::string>> _scopes;
  // Every source name declared so far in the current function (plus the internal
  // names handed out). Used to alpha-rename sibling-scope shadowing too, not
  // just names that are still visible in an enclosing scope. The names
  // themselves are made unique by IRModule::freshName.
  std::unordered_set<std::string> _seenNames;
  // Names this region references but never declares -- storage that lives
  // outside the region (a global, or an enclosing function's local), whether
  // the reference is a read (varRef) or a write (an assignment target). A later
  // declaration of one of them is alpha-renamed, because variables are interned
  // by name and the two would otherwise be the same node.
  std::unordered_set<std::string> _externallyReferenced;
  // Every identifier the function text mentions (reads, writes, declarations,
  // callees). Reserved before the first alpha-rename so a generated name cannot
  // collide with a spelling the builder has not reached yet -- in particular an
  // external name read later in the body (`x__s` read after a shadowed `x` was
  // renamed to `x__s`).
  std::unordered_set<std::string> _sourceNames;

  // Vector lowering state (only used when config.lowerVectors is set).
  int _vecDim = 0;
  std::unordered_set<std::string> _vectorVars;
  std::vector<std::unordered_map<std::string, VecLocalBinding>>
      _vecLocalScopes;
};

}  // namespace cse
