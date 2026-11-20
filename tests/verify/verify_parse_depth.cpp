// The nesting cap must cover every recursive frontend path, not just parseExpr.
//
// 60k unary minus operators, a 60k-deep assignment chain, 60k nested `{ }`
// blocks and 60k unbraced `if`s each used to recurse without a counter and
// killed the process with SIGSEGV. The parser now enforces the same 512-level
// bound in parseAssignment/parseUnary and in parseStmt (which every nested
// block, if and for body re-enters), and reports the typed `CSE-PARSE-DEPTH`
// diagnostic that makes the driver pass the region through.
//
// A comfortably nested expression must still parse: the cap is a guard, not a
// new restriction on real code.
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_parse_depth.cpp bin/libcse.a
#include <cstdio>
#include <string>
#include <vector>

#include "config/cse_config.h"
#include "frontend/diagnostics.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"

namespace {

int failures = 0;

void expect(const char* what, bool ok, const std::string& detail = "") {
  if (!ok) ++failures;
  std::printf("%-58s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok && !detail.empty()) std::printf("      %s\n", detail.c_str());
}

// Parse one region body; returns the diagnostic code on a CSEError, else "".
std::string parseOutcome(const std::string& src) {
  cse::CSEConfig config;
  cse::Lexer lexer(src, config);
  std::vector<cse::Token> tokens = lexer.tokenize();
  cse::Parser parser(tokens, config);
  try {
    parser.parseAll();
  } catch (const cse::CSEError& e) {
    return e.diagnostic().code;
  }
  return "";
}

void expectDepth(const char* what, const std::string& src) {
  const std::string code = parseOutcome(src);
  expect(what, code == "CSE-PARSE-DEPTH",
         code.empty() ? "parsed without a diagnostic" : "code=" + code);
}

}  // namespace

int main() {
  const int kDeep = 60000;

  expectDepth("60000 unary minus operators",
              "double f(double x) { return " + std::string(kDeep, '-') + "x; }");

  expectDepth("60000-link assignment chain",
              "double f(double x) { double y = 0.0; " +
                  [&] {
                    std::string s;
                    for (int i = 0; i < kDeep; ++i) s += "x = ";
                    return s;
                  }() +
                  "y; return x; }");

  expectDepth("60000 nested blocks",
              "double f(double x) { " + std::string(kDeep, '{') +
                  "x = 1.0;" + std::string(kDeep, '}') + " return x; }");

  std::string ternaryChain = "int f(int k) { return ";
  for (int i = 0; i < kDeep; ++i) ternaryChain += "k ? 1 : ";
  ternaryChain += "0; }";
  expectDepth("60000-link ternary chain", ternaryChain);

  std::string nestedIf = "double f(int k) { ";
  for (int i = 0; i < kDeep; ++i) nestedIf += "if (k) ";
  nestedIf += "k = 0; return 0.0; }";
  expectDepth("60000 nested unbraced ifs", nestedIf);

  // Left-associative binary chains are built in a loop, so they never raise the
  // recursion counter. The built AST is still n deep, and the crash happened
  // later -- in any recursive walk, or in the recursive unique_ptr destructor
  // while unwinding. The post-parse check measures the tree iteratively and
  // releases it iteratively before throwing.
  auto flatSum = [](int n) {
    std::string s = "double f(double x) { return x";
    for (int i = 1; i < n; ++i) s += " + x";
    return s + "; }";
  };
  expect("512-term flat sum still parses", parseOutcome(flatSum(512)).empty());
  expectDepth("513-term flat sum", flatSum(513));
  expectDepth("60000-term flat sum", flatSum(60000));

  // Controls: one counted frame per nesting level, so the cap is the advertised
  // 512. 500 parentheses parse; 520 are rejected.
  expect("500 nested parentheses still parse",
         parseOutcome("double f(double x) { return " + std::string(500, '(') +
                      "x" + std::string(500, ')') + "; }")
             .empty());
  expectDepth("520 nested parentheses",
              "double f(double x) { return " + std::string(520, '(') + "x" +
                  std::string(520, ')') + "; }");
  expect("200 nested unary operators still parse",
         parseOutcome("double f(double x) { return " +
                      std::string(200, '-') + "x; }")
             .empty());

  if (failures == 0) std::printf("\nALL PARSE-DEPTH CHECKS PASSED\n");
  return failures == 0 ? 0 : 1;
}
