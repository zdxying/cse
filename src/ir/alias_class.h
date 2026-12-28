#pragma once
#include <string>

namespace cse {

// How the storage a declared type names relates to the declaring name. This is
// the one predicate behind both DCE's "is this owned local?" and the builder's
// "is this an aliasable parameter?".
//
//  * PrivateLocal -- a value parameter or a local scalar/object. Nothing
//    outside the function can name it, so it aliases no other root.
//  * Reference    -- `T&` (parameter or local). The name is a second name for
//    another object; `double& r = x;` makes `r` and `x` the same storage.
//  * Pointer      -- `T*`. The pointer variable is private, but the pointee it
//    selects may be reachable through other pointers.
//  * Array        -- `T[]` / `T[N]`. The elements may be reached through
//    another pointer to the same buffer.
//  * Global       -- not declared in this function: storage that outlives the
//    call and can be named from anywhere.
//  * NoAlias      -- the caller guarantees this root aliases nothing else
//    (not produced; CSEConfig::noAlias is handled by AliasInfo).
//  * Unknown      -- the spelling names neither a builtin value type nor a
//    syntactic reference/pointer/array, and no type fact resolved it. A typedef
//    for `double&` arrives as a bare identifier (`RealRef`), so the class
//    cannot be recovered from the spelling alone. Everything that asks "is
//    this private storage?" must answer conservatively: the name may be
//    another name for caller storage.
enum class AliasClass {
  PrivateLocal,
  Reference,
  Pointer,
  Array,
  Global,
  NoAlias,
  Unknown,
};

// Classify a declared type by its spelling, using exact identifier tokens. A
// type this cannot resolve is Unknown, never PrivateLocal. PrivateLocal means
// "not reachable by another root", not "assignment is side-effect free": DCE
// additionally assumes a trivial assignment, so a class with an effectful
// operator= is a known limitation. Dead-declaration removal requires
// `VarDeclIR::triviallyDeletable`, which is false for class types.
AliasClass classifyDeclaredType(const std::string& type);

// The value type named by a declaration spelling, with `const`/`volatile`/
// storage specifiers and `&` removed. Returns empty for pointer, array and
// template-id spellings; a bare identifier spelling is returned as written
// (a typedef may still name a reference, so a caller that needs to write
// through the result must check its alias class or use CSEConfig::valueTypeOf).
std::string declaredValueType(const std::string& type);

// May a write to one root of this class change a read of another aliasable
// root? Private locals and the caller's no-alias promise say no; a reference,
// pointer, array, global or unresolved type may name the same object as another
// such root.
bool isAliasableClass(AliasClass c);

}  // namespace cse
