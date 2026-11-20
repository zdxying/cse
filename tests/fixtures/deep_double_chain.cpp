// Chains of `* 2` must stay linear.
//
// `x * 2 -> x + x` is exact, but each application doubles the operand's
// *expanded* size: if the operand is itself the Add this rule built, the next
// `* 2` doubles it again, so n factors yield O(n) distinct nodes but 2^n printed
// terms. The default profile crashed on this shape (a recursive walk over the
// 2^n chain exhausted the stack) and `-s` emitted over a megabyte. The rule is
// now leaf-only: the outer multiplications stay, and the output is linear in n.
//
// The control that the exact rewrite still fires is the `return x + x;` shape
// check on effect_duplication's `double_plain`.

//@cse
double chain18(double x) {
  return x * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2;
}
