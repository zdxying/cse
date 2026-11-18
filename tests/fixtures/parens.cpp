// Operator-precedence fixtures. Every case is a parenthesized expression whose
// meaning changes if the code generator drops the parentheses.
//
// `childNeedsParens` used to test the parent's left-associativity, which holds
// for every binary operator in this IR, so a right child at equal precedence
// never got parentheses: `a / (b * c)` came out as `a / b * c`. Each shape gets
// its own function so the regression is measured per case.
//
// The `a - (b +/- c)` shapes only diverge under `-s`: with the default profile
// ReassociatePass happens to normalize them into an equivalent form, which is
// why the defect stayed hidden. Both configurations run this fixture.

//@cse
double sub_sub(double a, double b, double c) { return a - (b - c); }
//@cse
//@cse
double sub_add(double a, double b, double c) { return a - (b + c); }
//@cse
//@cse
double add_sub(double a, double b, double c) { return a + (b - c); }
//@cse
//@cse
double div_mul(double a, double b, double c) { return a / (b * c); }
//@cse
//@cse
double div_div(double a, double b, double c) { return a / (b / c); }
//@cse
//@cse
int mul_div(int a, int b, int c) { return a * (b / c); }
//@cse
//@cse
int mod_mod(int a, int b, int c) { return a % (b % c); }
//@cse
//@cse
double nested_right(double a, double b, double c, double d) {
  return a - (b - (c - d));
}
//@cse
//@cse
double left_chain(double a, double b, double c) { return a - b - c; }
//@cse
//@cse
double grouped_left(double a, double b, double c) { return (a - b) - c; }
//@cse
// A cast applies to a unary-expression, and the multiplicative operators sit
// one level below a cast. The operand test compared against the multiplicative
// level itself, so every `(double)(a * b)` shape printed as `(double)a * b`.
// The float cast on the product makes the difference numeric: `(float)(a * d)`
// rounds the product, `(float)a * d` keeps it in double.
//@cse
double cast_mul(int a, double d) { return (float)(a * d); }
//@cse
// Integer division under the cast: (double)(7 / 2) is 3, (double)7 / 2 is 3.5.
//@cse
double cast_div(int a, int b) { return (double)(a / b); }
//@cse
// `%` needs integral operands, so the dropped parentheses here do not even
// compile: (double)a % b is ill-formed.
//@cse
double cast_mod(int a, int b) { return (double)(a % b); }
// A call's callee is the base of a postfix expression, exactly like a
// subscript or member base: a conditional or unary callee needs parentheses.
double parens_plus1(double x) { return x + 1.0; }
double parens_minus1(double x) { return x - 1.0; }
// A unary operator on a callable stays valid C++ for a class type, which lets
// the emitted `(-f)(x)` be compiled and checked numerically. Dropping the
// parentheses turns it into `-f(x)`, the negation of the result.
struct ParensNeg {
  ParensNeg operator-() const { return ParensNeg(); }
  double operator()(double x) const { return -x; }
};
//@cse
double ternary_callee(int c, double x) {
  return (c ? parens_plus1 : parens_minus1)(x);
}
//@cse
double unary_callee(ParensNeg f, double x) { return (-f)(x); }
//@cse
