// A value-position assignment has no IR node of its own, and must not be
// silently mis-lowered.
//
// `double y = (x += 1.0);` used to emit `double y = x + 1.0;`: the compound
// operator was dropped and the store disappeared. A rule that repeats an
// operand could likewise duplicate a plain `(x = a)` store. The builder now
// rejects every assignment expression that reaches a value position with a typed
// CSEError (`CSE-BUILD-ASSIGN-EXPR`), which the driver turns into "region
// passed through unchanged" -- a diagnosable outcome, not wrong code.
//
// Statement-position assignments, element/member stores and the normalized
// `for` update keep working; this verifier pins both sides.
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_assign_expression.cpp bin/libcse.a
#include <cstdio>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "config/cse_config.h"
#include "driver/file.h"
#include "frontend/diagnostics.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "ir/ir_module.h"
#include "lower/ir_builder.h"

namespace {

int failures = 0;

void expect(const char* what, bool ok, const std::string& detail = "") {
  if (!ok) ++failures;
  std::printf("%-62s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok && !detail.empty()) std::printf("      %s\n", detail.c_str());
}

// Build one region body. Returns the diagnostic code on a CSEError, or an empty
// string when the build succeeded.
std::string buildOutcome(const std::string& src) {
  cse::CSEConfig config;
  cse::Lexer lexer(src, config);
  std::vector<cse::Token> tokens = lexer.tokenize();
  cse::Parser parser(tokens, config);
  auto parsed = parser.parseAll();
  try {
    for (auto& fn : parsed.functions) {
      cse::IRModule module;
      cse::IRBuilder builder(&module, config);
      builder.buildFunction(*fn);
    }
  } catch (const cse::CSEError& e) {
    return e.diagnostic().code;
  }
  return "";
}

void expectRejected(const char* what, const std::string& src) {
  const std::string code = buildOutcome(src);
  expect(what, code == "CSE-BUILD-ASSIGN-EXPR",
         code.empty() ? "built without a diagnostic" : "code=" + code);
}

void expectBuilt(const char* what, const std::string& src) {
  const std::string code = buildOutcome(src);
  expect(what, code.empty(), "code=" + code);
}

}  // namespace

int main() {
  expectRejected("compound assign in a declaration initializer",
                 "double f(double x) { double y = (x += 1.0); return y; }");
  expectRejected("assign as a multiplicand",
                 "double f(double x) { return (x = 2.0) * 2.0; }");
  expectRejected("two assign expressions in one expression",
                 "double f(double x) { return (x = 2.0) + (x = 2.0); }");
  expectRejected("assign through an element lvalue",
                 "double f(double* a, double x) { return (a[0] = x) * 2.0; }");
  expectRejected("assign in an if condition",
                 "double f(double* a, double x) {"
                 "  if ((a[0] = x)) return 1.0; return 0.0; }");
  expectRejected("non-variable for-update target",
                 "double f(double* a, double x) {"
                 "  for (int i = 0; i < 2; a[0] = x) { x = x + 1.0; }"
                 "  return x; }");

  expectBuilt("statement compound assign",
              "double f(double x) { x += 1.0; return x; }");
  expectBuilt("element compound store",
              "double f(double* p, double x) { p[0] += x; return p[0]; }");
  expectBuilt("element store statement",
              "double f(double* p, double x) { p[0] = x; return p[0]; }");
  expectBuilt("variable for-update target",
              "double f(double x) {"
              "  for (int i = 0; i < 2; i = i + 1) { x = x + 1.0; }"
              "  return x; }");

  // The driver must pass the region through unchanged and report it, so the
  // dropped store cannot masquerade as a successful optimization.
  {
    cse::driver::FileOptions options;
    std::ostringstream diagnostics;
    options.diagnostics = &diagnostics;
    options.inputPath = "assign.cpp";
    const std::string src =
        "//@cse\ndouble f(double x) {\n  double y = (x += 1.0);\n  return y;\n}\n//@cse\n";
    auto result = cse::driver::optimizeFile(src, options);
    expect("driver passes the region through",
           result.unsupportedRegions == 1 &&
               result.output.find("(x += 1.0)") != std::string::npos,
           result.output);
    expect("a legal unsupported region keeps exit 0",
           result.exitCode == 0);
  }

  if (failures == 0)
    std::printf("\nALL ASSIGN-EXPRESSION CHECKS PASSED\n");
  return failures == 0 ? 0 : 1;
}
