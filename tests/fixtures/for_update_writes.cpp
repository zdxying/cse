// End-to-end twins for the `for`-update write-set hole.
//
// The builder normalizes a postfix update on a non-variable lvalue
// (`a[i]++`, `s.f++`) into `updateOp` plus the lvalue operand. The write is
// therefore not a DAG Inc node, and the write set used to record only a bare
// `Variable` update. CSE then hoisted a load across the loop and ValueProp
// inlined an initializer across the mutation:
//
//   sf_forupd_element: `t = a[1]` is reused after the loop even though the
//                      update incremented a[1].
//   sf_forupd_member:  `t = s.f` is inlined to the loop's `s.f`, which the
//                      update changes every iteration.
//
// Both loops advance `i` in the body, so the fixtures terminate; the update
// slot only mutates the element/member. The `ref_` twins are unmarked and are
// compared against the optimized `sf_` output by verify_for_update_writes.cpp
// (default and -s) and by twin_run (-s).

struct ForUpdateBox {
  double f;
};

//@cse
double sf_forupd_element() {
  double a[8];
  a[0] = 1.0;
  a[1] = 5.0;
  double t = a[1];
  for (int i = 0; i < 2; a[i]++) {
    ++i;
  }
  return a[1] + t;
}

double ref_forupd_element() {
  double a[8];
  a[0] = 1.0;
  a[1] = 5.0;
  double t = a[1];
  for (int i = 0; i < 2; a[i]++) {
    ++i;
  }
  return a[1] + t;
}

//@cse
double sf_forupd_member() {
  ForUpdateBox s;
  s.f = 5.0;
  double t = s.f;
  double acc = 0.0;
  for (int i = 0; i < 2; s.f++) {
    acc += t;
    ++i;
  }
  return acc;
}

double ref_forupd_member() {
  ForUpdateBox s;
  s.f = 5.0;
  double t = s.f;
  double acc = 0.0;
  for (int i = 0; i < 2; s.f++) {
    acc += t;
    ++i;
  }
  return acc;
}
