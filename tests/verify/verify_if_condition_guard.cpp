// Shape oracle for top-level `if` conditions.
//
// `if (k && (10 / k))` evaluates the division only when `k` is non-zero. CSE
// used to extract `10 / k` (and then the whole `&&`) above the `if`, so the
// division ran unconditionally. At `k == 0` that is integer division by zero --
// undefined behaviour, which a compiler is free to optimize away instead of
// trapping, so a value differential cannot be the oracle. This verifier asks
// the driver for the emitted code and pins the shape:
//
//   * the safe rewrite hoists the *whole* `k && 10 / k` (its short circuit is
//     preserved inside the temporary), so the text `k && 10 / k` appears;
//   * a standalone top-level `= 10 / k;` initializer is the miscompile and must
//     never appear.
//
// The same check runs for `||`. The `if_pure` control pins the other direction:
// a condition that cannot trap may still be shared, so the fix is not "disable
// extraction out of an if".
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_if_condition_guard.cpp bin/libcse.a
#include <cstdio>
#include <string>

#include "config/cse_config.h"
#include "driver/optimize.h"

namespace {

int failures = 0;

void expect(const char* what, bool ok, const std::string& code) {
  if (!ok) ++failures;
  std::printf("%-58s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok) std::printf("      generated:\n%s\n", code.c_str());
}

std::string optimize(const std::string& src) {
  cse::driver::OptimizeOptions options;
  options.config = cse::CSEConfig{};
  return cse::driver::optimizeRegion(src, options).code;
}

bool has(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

}  // namespace

int main() {
  {
    const std::string src =
        "int f(int k) {"
        "  int a = 0;"
        "  if (k && (10 / k)) a = 1;"
        "  if (k && (10 / k)) a = a + 2;"
        "  return a;"
        "}";
    const std::string code = optimize(src);
    expect("&&: whole short-circuit may be hoisted", has(code, "&& 10 / k"),
           code);
    expect("&&: division is not hoisted unconditionally",
           !has(code, "= 10 / k;"), code);
  }
  {
    const std::string src =
        "int f(int k) {"
        "  int a = 0;"
        "  if (!k || (10 / k)) a = 1;"
        "  if (!k || (10 / k)) a = a + 2;"
        "  return a;"
        "}";
    const std::string code = optimize(src);
    expect("||: whole short-circuit may be hoisted", has(code, "|| 10 / k"),
           code);
    expect("||: division is not hoisted unconditionally",
           !has(code, "= 10 / k;"), code);
  }
  {
    const std::string src =
        "double f(double a, double b, int k) {"
        "  double s = 0.0;"
        "  if (k && (a * b > 0.0)) s = a * b;"
        "  if (k && (a * b > 0.0)) s = s + a * b;"
        "  return s;"
        "}";
    const std::string code = optimize(src);
    expect("a pure condition is still shared", has(code, "_cse_"), code);
    expect("a pure product is still shared", has(code, "a * b"), code);
  }

  if (failures == 0) std::printf("\nALL IF-CONDITION-GUARD CHECKS PASSED\n");
  return failures == 0 ? 0 : 1;
}
