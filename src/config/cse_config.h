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
  // If false, preserve the type as a cast: Type{expr} -> (Type)expr.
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
  // Declarations outside the //@cse region are still visible to it:
  // `using RealRef = double&;` above the marker makes `RealRef y` a reference,
  // not a by-value struct. The file driver fills these from the whole source; a
  // caller optimizing a bare region may leave them empty, and then an
  // unresolved spelling is `AliasClass::Unknown`, which stays conservative.
  //
  // `typeAliases` maps an alias name to its underlying spelling.
  // `valueTypeNames` holds struct/class/enum names, a parameter of which is a
  // by-value copy rather than a second name for caller storage.
  std::unordered_map<std::string, std::string> typeAliases;
  std::unordered_set<std::string> valueTypeNames;

  // Treat an operand whose numeric kind cannot be proven (a load, call or
  // template-dependent member) as floating. Read wherever a constant's kind
  // decides a rewrite: the replacing identities (`x * 0`, `x - x`, `0 / x`,
  // `x / x`) and constant dropping (`x * 1`, `x / 1`, `x + 0`, `x - 0`). The
  // result must keep the expression's kind: an integer `0` for a double product
  // turns an enclosing `/ 4` into integer division, so an unprovable kind skips
  // the rewrite.
  //
  // Off by default: integer arithmetic is legal, and `(0 * x + 2) / 4` is 0,
  // not 0.5. A project whose fields are all floating (FreeLB sets it) recovers
  // the fold for `0 * cell[i]`, whose zero is an *integer* literal.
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

  // Value type of a declared root without reference/cv qualifiers, for passes
  // that need a private local matching that root. A project whose vector type
  // carries its element type in the spelling supplies it here (e.g. FreeLB
  // `Vector<T, LatSet::d>` -> `T`). When null, callers fall back to
  // `declaredValueType()` for plain scalar spellings.
  std::function<std::string(const std::string&)> valueTypeOf = nullptr;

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
