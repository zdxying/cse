#pragma once
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cse {

// Opaque to this header: the signatures below take references/pointers and an
// enum with a fixed underlying type, so the types stay incomplete here.
struct Token;
enum class OpCode : int;
class IRModule;
struct DAGNode;

// Configuration for the CSE frontend (lexer + parser) and optimization passes.
// Controls generic C++ behavior, the level of algebraic assumptions the
// optimizer is allowed to make, and optional project-specific hooks.
//
// Defaults are *conservative* (safe for generic C++): the optimizer will not
// assume numeric commutativity/associativity unless the caller opts in.
struct CSEConfig {
  // Token filter: return true to skip a token during lexing.
  // nullptr = no filtering (pass all tokens through).
  std::function<bool(const Token&)> tokenFilter = nullptr;

  // If true, desugar Type{expr} to just expr (CSE-friendly).
  // If false, brace initialization does not parse; the region is skipped.
  bool simplifyBraceInit = true;

  // ---- Semantics / safety ------------------------------------------------

  // Assume `+` and `*` are commutative for the operand types. Required for
  // operand reordering and factor extraction. Off by default (unsafe for
  // user-defined operator overloads).
  bool assumeNumericCommutative = false;

  // Assume `+` and `*` are associative. Required for reassociation and
  // constant-factor merging. Off by default.
  bool assumeNumericAssociative = false;

  // Allow reassociating floating-point additions (violates IEEE-754).
  // Only meaningful when assumeNumericAssociative is true.
  bool allowFpReassoc = false;

  // Allow the special-value identities (`x / x`, `0 / x`, `x - x`, `x * 0`) and
  // the signed-zero ones (`x + 0 -> x`, `0 - x -> -x`):
  //   x / x -> 1   and   0 / x -> 0    (both need x != 0)
  //   x - x -> 0   and   x * 0 -> 0    (both need x finite, i.e. not inf/NaN)
  // Commutativity and associativity do not imply these: they additionally
  // require division to be total and the expressions to stay finite. Off by
  // default.
  bool allowUnsafeFpIdentities = false;

  // Assume that distinct pointer/array parameters do not alias. When false, no
  // load through a pointer/array parameter is shareable -- including through a
  // `const T*`, which promises only that the pointee is not written *through
  // that pointer*. See IRBuilder::isReadOnlyRoot.
  bool noAlias = false;

  // ---- Declared-type facts ----------------------------------------------
  //
  // A //@cse region is optimized on its own, but the declarations around it are
  // not: `using RealRef = double&;` written above the marker makes a parameter
  // that reads `RealRef y` a reference, and without this table the builder
  // cannot tell it from a by-value struct parameter. The file driver fills
  // these from the whole source; a caller that optimizes a bare region may
  // leave them empty, in which case an unresolved spelling is
  // `AliasClass::Unknown` and every consumer stays conservative.
  //
  // `typeAliases` maps an alias name to its underlying type spelling.
  // `valueTypeNames` holds struct/class/enum names: a parameter of such a type
  // is a by-value copy, not a second name for caller storage.
  std::unordered_map<std::string, std::string> typeAliases;
  std::unordered_set<std::string> valueTypeNames;

  // Assume an operand whose numeric kind cannot be proven (a load, a call, a
  // template-dependent member) is floating. It is read wherever a constant's
  // kind decides a rewrite: the constant-replacing identities (`x * 0`,
  // `x - x`, `0 / x`, `x / x`) and dropping a constant (`x * 1`, `x / 1`,
  // `x + 0`, `x - 0`). The result must keep the expression's kind -- an
  // integer `0` for a double product turns an enclosing `/ 4` into integer
  // division; when the kind cannot be proven the rewrite is skipped.
  //
  // Off by default: a generic C++ caller may feed integer arithmetic, where
  // `(0 * x + 2) / 4` is 0 and must not become 0.5. A project whose fields are
  // all floating (FreeLB sets it) recovers the fold for `0 * cell[i]`, whose
  // zero coefficient is an *integer* literal.
  bool assumeFloatOperands = false;

  // Predicate deciding whether a function call is pure (no side effects, result
  // depends only on arguments). Unknown calls are treated as impure. The built-in
  // math set applies only to a qualified free call (`std::sqrt`), not a bare name.
  std::function<bool(const std::string&)> isPureFunction = nullptr;

  // ---- Project-specific hooks --------------------------------------------

  // Resolve a source-level name to a constant DAG node (e.g. compile-time
  // numeric members of a project type). Return nullptr to leave the name as a
  // variable. Optional.
  std::function<DAGNode*(IRModule&, const std::string&)> resolveName = nullptr;

  // Lower fixed-size value types (e.g. `Vector<T,N>`) to per-component scalars
  // so componentwise arithmetic (+, -, *, /) and dot products can be CSE'd.
  //   - `vectorDim`: number of components.
  //   - `isVectorType`: classifies a declared type as vector-valued.
  //   - `isVectorProducingCall`: marks a call whose result is a vector (e.g. a
  //     project vector accessor).
  bool lowerVectors = false;
  int vectorDim = 0;
  std::function<bool(const std::string&)> isVectorType = nullptr;
  std::function<bool(const std::string&)> isVectorProducingCall = nullptr;

  // Name of the scalar variable holding component `idx` of a lowered vector
  // local, so later passes can fold `v[idx]` to that variable (e.g.
  // `("v", 1) -> "v_1"`). Optional.
  std::function<std::string(const std::string&, long long)> vectorLocalName =
      nullptr;

  // Values for non-type template parameters or other compile-time names of a
  // project type (e.g. a template size parameter). Folded only by vector lowering.
  std::unordered_map<std::string, double> constBindings;

  // ---- Cost model hooks ---------------------------------------------------
  // All optional. When a hook is null the model falls back to a conservative
  // scalar interpretation.

  // Number of scalar lanes for a declared type (0/1 = scalar). Used to tag
  // vector-valued variables/dag nodes and to weight vector arithmetic.
  std::function<int(const std::string& type)> vectorLanes = nullptr;

  // Number of scalar lanes produced by a call (0/1 = scalar). Consulted by the
  // cost model to classify compound expressions; falls back to
  // isVectorProducingCall ? vectorDim : 0 when null.
  std::function<int(const std::string& callee)> callResultLanes = nullptr;

  // Scalar FLOP cost of a pure call given the callee name and the lane count
  // of each argument. Return a negative value to mark the call unmodeled
  // (charged 0 and counted in CostResult::unmodeledCalls).
  std::function<long long(const std::string& callee,
                          const std::vector<int>& argLanes)>
      callCost = nullptr;

  // Scalar FLOP cost + result lane count of a `+ - * /` binary op given the
  // operand lane counts. Writes the FLOP cost to `flops` and returns the
  // result lane count (0/1 = scalar). When null, a binary op costs 1 FLOP and
  // is scalar.
  std::function<int(OpCode op, int aLanes, int bLanes, long long& flops)>
      binaryOpCost = nullptr;
};

}  // namespace cse
