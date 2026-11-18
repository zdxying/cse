// Differential check that the generated code preserves the parenthesisation of
// the source. Every case is recomputed here in the unoptimized formulation.
//
// Compile against the default-profile output by default, or against another
// generated header via -DCSE_INPUT='"<name>"' (run_tests.sh uses this for -s).
#include <cmath>
#include <cstdio>

#ifdef CSE_INPUT
#include CSE_INPUT
#else
#include "parens.cpp.cse"
#endif
#include "harness.h"

int main() {
  check("a-(b-c)", sub_sub(10, 3, 1), 10.0 - (3.0 - 1.0));
  check("a-(b+c)", sub_add(10, 3, 1), 10.0 - (3.0 + 1.0));
  check("a+(b-c)", add_sub(10, 3, 1), 10.0 + (3.0 - 1.0));
  check("a/(b*c)", div_mul(1, 2, 3), 1.0 / (2.0 * 3.0));
  check("a/(b/c)", div_div(1, 2, 3), 1.0 / (2.0 / 3.0));
  // Integer division is where dropping the parentheses on `a * (b / c)` is
  // plainly wrong: 2 * (3 / 2) is 2, while 2 * 3 / 2 is 3.
  checkInt("a*(b/c)", mul_div(2, 3, 2), 2 * (3 / 2));
  checkInt("a%(b%c)", mod_mod(10, 7, 4), 10 % (7 % 4));
  check("a-(b-(c-d))", nested_right(10, 3, 7, 2), 10.0 - (3.0 - (7.0 - 2.0)));
  // Left-nested chains round-trip without parentheses, and must keep doing so.
  check("a-b-c", left_chain(10, 3, 1), 10.0 - 3.0 - 1.0);
  check("(a-b)-c", grouped_left(10, 3, 1), (10.0 - 3.0) - 1.0);
  // Casts of a multiplicative operand. The multiply case rounds differently:
  // (float)(3 * 0.1) rounds the product to 0.30000001192..., while
  // (float)3 * 0.1 stays a double 0.30000000000000004.
  check("(float)(a*d)", cast_mul(3, 0.1), (double)(float)(3 * 0.1));
  // (double)(7 / 2) is 3; (double)7 / 2 is 3.5.
  check("(double)(a/b)", cast_div(7, 2), 7 / 2);
  // A dropped parenthesis here does not compile ((double)a % b is ill-formed),
  // so reaching this check at all is part of the oracle.
  check("(double)(a%b)", cast_mod(10, 7), 10 % 7);
  // The callee of a call is a postfix base: `c ? f1 : f2(x)` is a different
  // expression (and ill-typed for two function pointers), so only the
  // parenthesized form compiles.
  check("(c?f:g)(x) true", ternary_callee(1, 5), 5.0 + 1.0);
  check("(c?f:g)(x) false", ternary_callee(0, 5), 5.0 - 1.0);
  // `(-f)(x)` negates the callable; `-f(x)` negates the result.
  ParensNeg neg;
  check("(-f)(x)", unary_callee(neg, 5), -5.0);

  return finish("PARENS");
}
