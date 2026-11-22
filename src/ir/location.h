#pragma once
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "alias_class.h"
#include "dag_node.h"
#include "ir_module.h"
#include "statement.h"

namespace cse {

// ===== The Location model =====
//
// Every question the passes ask about memory -- "which names does this
// statement write?", "may this read have changed across that write?", "is this
// storage private to the function?" -- used to be answered by a handful of
// independent walkers, each reducing an lvalue to a bare root-name string
// (`lvalueRoot`) and each carrying its own copy of the expression-slot list.
// They drifted: the write-set scanner once missed a declaration initializer,
// the DCE owned-name test once treated a reference parameter as a local.
//
// This module is the single authority for those questions. It answers them in
// terms of `Location` -- a root name plus how the location is reached within it
// -- so there is one place to change and one relation (`mayAlias`) to reason
// about.

// How a location is reached within its root.
enum class AccessKind {
  Direct,   // the root itself
  Indexed,  // root[...]
  Member,   // root.field
  Arrow,    // root->field
  Deref,    // *root
};

// A storage location: a root name and the access that selects within it.
// `unknown` marks a location that may name anything -- the wildcard an impure
// call (or a reference whose referent cannot be named) contributes.
//
// The root's alias class is not stored here: it is a property of the declared
// name (VarDeclIR::aliasClass / FuncParam::aliasClass, resolved by the builder),
// and storing it on every Location would only duplicate it.
struct Location {
  std::string root;
  AccessKind access = AccessKind::Direct;
  bool unknown = false;
};

bool operator==(const Location& a, const Location& b);

// May two locations denote the same object?
//
// The relation is deliberately the conservative one: two locations alias when
// they share a root (any access within a root reaches the same base storage),
// and anything may alias a location that is not nameable. Distinct roots are
// disjoint here -- write sets are already closed over reference-referent edges
// (AliasInfo::closeWrites), which is what makes two distinct roots genuinely
// independent.
bool mayAlias(const Location& a, const Location& b);

// A set of locations, plus a "may be anything" wildcard. Replaces the old
// `std::unordered_set<std::string>` whose `"*"` entry meant the same thing.
//
// The wildcard is tested separately from the locations, because callers want
// two different things from it:
//   * a *stability* check ("could this read have changed?") treats the wildcard
//     as reaching everything -- use `anything()` or `aliasesName()`;
//   * a *by-name* check ("is this exact name written?") must not -- an impure
//     call does not make `k` written just because it could write something --
//     use `containsRoot()`.
class LocationSet {
 public:
  void add(const Location& loc);
  // Add a location reached directly at `root` (no-op for an empty root, which
  // names no storage).
  void addRoot(const std::string& root, AccessKind access = AccessKind::Direct);
  void addUnknown() { _anything = true; }

  bool empty() const { return _items.empty() && !_anything; }
  bool anything() const { return _anything; }

  // Is the location `root` (reached directly) in the set? The wildcard is not a
  // match; test it with anything().
  bool containsRoot(const std::string& root) const;

  // May any location in the set denote the storage named `name`? The wildcard
  // matches everything.
  bool aliasesName(const std::string& name) const;

  const std::vector<Location>& items() const { return _items; }

 private:
  std::vector<Location> _items;
  bool _anything = false;
};

// Root name of an lvalue expression: `a[i].m` -> "a"; an expression that names
// no variable (a call result) -> "". The one definition of "the base name".
std::string locationRoot(DAGNode* n);

// The location an lvalue expression denotes: its root plus how it is reached.
Location locationOf(DAGNode* n);

// ===== Read / write collection =====

// Every variable name read by an expression / statement (deduplicated). Used
// for liveness-style questions ("is this declaration still referenced?").
void collectReadNames(DAGNode* e, std::unordered_set<std::string>& out);
void collectReadNames(StmtIR* stmt, std::unordered_set<std::string>& out);

// The reads whose *storage* a rewrite must keep stable: every variable name a
// call reads except its callee. A callee expression is not storage -- a write
// to a name that spells it does not change the call, and a call through a
// reassigned function-pointer variable is impure unless the project registered
// the callee by name. Use this for "may I reuse this across a write?"; use
// `collectReadNames` when counting whether a name is referenced at all.
void collectStableReadNames(DAGNode* e, std::unordered_set<std::string>& out);

// Every variable occurrence, counted. The read-counting walk (an element
// store's index counts as a use of the root, which keeps a declaration that is
// only ever stored into from looking unused).
void countReadNames(DAGNode* e, std::unordered_map<std::string, int>& out);
std::unordered_map<std::string, int> countReadNames(StmtIR* root);

// Every name a statement mentions: reads, write targets and the names a
// declaration introduces. (CounterProp -- the FreeLB plugin's post-algebra
// pass -- needs the declarations for its vector-local resolver, which a pure
// read walk does not report.)
void collectMentionedNames(StmtIR* stmt, std::unordered_set<std::string>& out);

// Every location an expression / statement writes. An impure call contributes
// the wildcard: it may write any global and anything reachable from an
// argument. A structured store (`a[i] = v;`, `p->f = v;`) records the location
// of its lvalue, and a `for` update the builder normalized out of the
// expression tree is added explicitly.
void collectWriteLocations(DAGNode* e, LocationSet& out);
void collectWriteLocations(StmtIR* stmt, LocationSet& out);

// ===== Alias information for one function =====

// Reference-referent tracking for a function body.
//
// A reference local names another object (`double& r = x;`); a write through
// `r` writes `x`. AliasInfo records those edges and closes a written set over
// them, so a consumer that asks "is `x` written?" sees the write through `r`.
// A reference whose referent is not a plain name (`T& r = f();`) contributes
// the wildcard instead.
//
// Reference *parameters* are not tracked: their referent is the caller's object
// and resolving it needs call-site knowledge the tool does not have. They are
// handled by the builder's root rules (a load through a reference/pointer
// parameter is not shareable).
class AliasInfo {
 public:
  // `sig` supplies the parameter types; `crossAliasable` enables the
  // conservative rule for a function compiled without CSEConfig::noAlias (see
  // writeAffectsRead). `sig` defaults to null (body only) and `crossAliasable`
  // to true, the conservative cross-root reading.
  static AliasInfo build(const StmtIR* body, const FuncSignature* sig = nullptr,
                         bool crossAliasable = true);

  // Add to `written` every root reachable from a root already in it by a
  // reference chain, to a fixed point. A root whose referent is unknown makes
  // the whole set "anything".
  void closeWrites(LocationSet& written) const;

  // The write set of `stmt`, closed over reference-referent edges. This is the
  // entry point every pass should use: assembling the set by hand
  // (`collectWriteLocations` + `closeWrites`) is what let a pass forget the
  // closure -- or a whole statement shape -- and forward a stale value.
  LocationSet writtenBy(StmtIR* stmt) const;

  // Is `name` the referent of some reference declaration in this body -- i.e.
  // the object a `T& r = name;` binds to?
  //
  // Such a name is an *lvalue binding target*, not a value, and must not be
  // value-propagated. Copying its initializer to `T& r = name;` would bind the
  // reference to an rvalue: ill-formed for a non-const `T&`, and a silently
  // different object (a temporary) for a `const T&`. Even rewriting only its
  // other uses and dropping its declaration leaves the binding dangling. A
  // pass that inlines locals must therefore treat a referent as non-inlinable.
  bool isAliasedReferent(const std::string& name) const;

  // May the writes in `written` change the value observed by reading `name`?
  //
  // The mirror of the closure `writtenBy` applies to writes: reading a
  // reference local observes its referent's storage (`s3 -> r2 -> b` means
  // reading `s3` observes `b`), so `name` is closed over reference edges before
  // the comparison. Without this a consumer comparing a raw read name against
  // the referent-closed write set sees two disjoint roots where the storage is
  // in fact the same -- and reuses a value across a write that changed it. A
  // read through a reference whose referent is not a name observes arbitrary
  // storage, so any write may affect it.
  bool writeAffectsRead(const LocationSet& written,
                        const std::string& name) const;

  // May the storage named `name` be reached through another root? False for a
  // private local; true for a reference/pointer/array/global or a type the
  // classification cannot resolve. A parameter root answers true even under
  // `CSEConfig::noAlias`: the licence separates it from *other parameters*
  // only, not from a local pointer the function creates or from a global.
  bool isAliasableRoot(const std::string& name) const;

  // Record a name a pass just declared as private storage. A pass may create a
  // temporary after building its AliasInfo; without this the name is unknown to
  // the analysis and `isAliasableRoot` falls back to "external, may alias",
  // which would refuse the very sharing the temporary was created for.
  void notePrivateRoot(const std::string& name);

 private:
  void scan(const StmtIR* stmt);
  // Record a declaration that introduces a reference (`T& r = x;`) -- the edge
  // `r -> x` (or a wildcard when the referent is not a plain name). Called for a
  // VarDecl wherever it appears, including a `for`-init.
  void recordRefDecl(const VarDeclIR* decl);

  // Is `name` an aliasable parameter of the function? These are the only
  // roots the `noAlias` licence separates from one another.
  bool isParamRoot(const std::string& name) const {
    return _paramRoots.count(name) != 0;
  }

  // reference name -> the root it names (the root may itself be a reference).
  std::unordered_map<std::string, std::string> _referentOf;
  // reference names whose referent is not a plain name: a write through one may
  // reach any name.
  std::unordered_set<std::string> _unknownReferent;
  // Every root whose declared type may alias another root (see
  // isAliasableRoot). Populated whether or not `_crossAliasable` is set: a
  // local pointer/array root stays aliasable even under `noAlias`, because the
  // function can create the alias itself. `_declaredRoots` distinguishes a
  // private root from a name the body never declares (a global).
  std::unordered_set<std::string> _aliasableRoots;
  std::unordered_set<std::string> _declaredRoots;
  // The subset of `_aliasableRoots` that arrived as function parameters.
  std::unordered_set<std::string> _paramRoots;
  // Whether distinct *parameters* may alias each other (`!noAlias`).
  bool _crossAliasable = false;
};

}  // namespace cse
