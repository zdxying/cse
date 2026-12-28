// Classifier oracle for declared-type spellings.
//
// Both classifiers used substring matching. `numericKindOfType("interval")`
// contains "int" and returned Int, so `0 * a` (a user type) could be folded to
// an integer zero and turn an enclosing `/ 4` into integer division.
// `classifyDeclaredType` treated every spelling without `&`, `*` or `[` as a
// private local, so a typedef for a reference was owned storage.
//
// This pins exact identifier-token matching: a user type name that merely
// contains a builtin type's letters stays Unknown, and a qualified/base-type
// spelling the frontend understands keeps its meaning.
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_type_classification.cpp bin/libcse.a
#include <cstdio>
#include <string>

#include "ir/location.h"
#include "ir/ir_module.h"

namespace {

int failures = 0;

void expectKind(const char* type, cse::NumericKind want) {
  const cse::NumericKind got = cse::numericKindOfType(type);
  const bool ok = got == want;
  if (!ok) ++failures;
  std::printf("numericKindOfType(%-22s) = %s  %s\n", type,
              got == cse::NumericKind::Float
                  ? "Float"
                  : got == cse::NumericKind::Int ? "Int" : "Unknown",
              ok ? "OK" : "FAIL");
}

const char* className(cse::AliasClass c) {
  switch (c) {
    case cse::AliasClass::PrivateLocal: return "PrivateLocal";
    case cse::AliasClass::Reference: return "Reference";
    case cse::AliasClass::Pointer: return "Pointer";
    case cse::AliasClass::Array: return "Array";
    case cse::AliasClass::Global: return "Global";
    case cse::AliasClass::NoAlias: return "NoAlias";
    case cse::AliasClass::Unknown: return "Unknown";
  }
  return "?";
}

void expectClass(const char* type, cse::AliasClass want) {
  const cse::AliasClass got = cse::classifyDeclaredType(type);
  const bool ok = got == want;
  if (!ok) ++failures;
  std::printf("classifyDeclaredType(%-22s) = %-12s %s\n", type, className(got),
              ok ? "OK" : "FAIL");
}

void expectValueType(const char* type, const char* want) {
  const std::string got = cse::declaredValueType(type);
  const bool ok = got == want;
  if (!ok) ++failures;
  std::printf("declaredValueType(%-22s) = %-14s %s\n", type,
              got.empty() ? "<empty>" : got.c_str(), ok ? "OK" : "FAIL");
}

void expectAliasable(const char* what, cse::AliasClass c, bool want) {
  const bool ok = cse::isAliasableClass(c) == want;
  if (!ok) ++failures;
  std::printf("isAliasableClass(%-16s) = %s %s\n", what,
              want ? "true" : "false", ok ? "OK" : "FAIL");
}

}  // namespace

int main() {
  // A name that contains "int" is not the type `int`.
  expectKind("interval", cse::NumericKind::Unknown);
  expectKind("intensity", cse::NumericKind::Unknown);
  expectKind("intercept", cse::NumericKind::Unknown);
  expectKind("myint", cse::NumericKind::Unknown);
  expectKind("pointers", cse::NumericKind::Unknown);

  // Real builtin spellings, including qualified and suffix forms.
  expectKind("int", cse::NumericKind::Int);
  expectKind("unsigned int", cse::NumericKind::Int);
  expectKind("long long", cse::NumericKind::Int);
  expectKind("bool", cse::NumericKind::Int);
  expectKind("uint32_t", cse::NumericKind::Int);
  expectKind("std::size_t", cse::NumericKind::Int);
  expectKind("double", cse::NumericKind::Float);
  expectKind("const float&", cse::NumericKind::Float);
  expectKind("double*", cse::NumericKind::Unknown);
  expectKind("Vector<double, 3>", cse::NumericKind::Unknown);
  expectKind("T", cse::NumericKind::Unknown);
  expectKind("Double", cse::NumericKind::Unknown);
  expectKind("INT", cse::NumericKind::Unknown);

  // Alias class: syntactic references/pointers/arrays, exact value types, and
  // a bare identifier that may be a typedef for any of them.
  expectClass("double&", cse::AliasClass::Reference);
  expectClass("const double&", cse::AliasClass::Reference);
  expectClass("double*", cse::AliasClass::Pointer);
  expectClass("double [8]", cse::AliasClass::Array);
  expectClass("unsigned int", cse::AliasClass::PrivateLocal);
  expectClass("const double", cse::AliasClass::PrivateLocal);
  expectClass("std::size_t", cse::AliasClass::PrivateLocal);
  expectClass("auto", cse::AliasClass::PrivateLocal);
  expectClass("Pair", cse::AliasClass::Unknown);
  expectClass("RealRef", cse::AliasClass::Unknown);
  expectClass("T", cse::AliasClass::Unknown);
  expectClass("t", cse::AliasClass::Unknown);
  expectClass("Float", cse::AliasClass::Unknown);
  expectClass("Vector<double, 3>", cse::AliasClass::Unknown);
  expectClass("R<double>", cse::AliasClass::Unknown);

  expectValueType("double&", "double");
  expectValueType("const double&", "double");
  expectValueType("unsigned int&", "unsigned int");
  expectValueType("std::size_t&", "std::size_t");
  expectValueType("double*", "");
  expectValueType("double [8]", "");
  expectValueType("Vector<double, 3>&", "");

  expectAliasable("PrivateLocal", cse::AliasClass::PrivateLocal, false);
  expectAliasable("Reference", cse::AliasClass::Reference, true);
  expectAliasable("Pointer", cse::AliasClass::Pointer, true);
  expectAliasable("Array", cse::AliasClass::Array, true);
  expectAliasable("Unknown", cse::AliasClass::Unknown, true);
  expectAliasable("NoAlias", cse::AliasClass::NoAlias, false);

  if (failures == 0)
    std::printf("\nALL TYPE-CLASSIFICATION CHECKS PASSED\n");
  return failures == 0 ? 0 : 1;
}
