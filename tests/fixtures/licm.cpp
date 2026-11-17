// LICM: hoist an invariant out of a loop that survives unrolling.
//
// The 100-iteration bounds are above LoopUnroll's limit, so the loops reach
// LICM. `licm_trap` and `licm_written` must stay untouched (non-speculatable
// division / a loop-written variable); `licm_local` pins that a body-local name
// is never hoisted out of its scope.

//@cse
double licm_basic(double a, double b) {
  double s = 0.0;
  for (int i = 0; i < 100; ++i) {
    s += a * b + a * b;
  }
  return s;
}

//@cse
double licm_trap(double k, int n) {
  double s = 0.0;
  for (int i = 0; i < n; ++i) {
    s += 1.0 / k;
  }
  return s;
}

//@cse
double licm_written(double a, double b) {
  double t = 1.0;
  double s = 0.0;
  for (int i = 0; i < 100; ++i) {
    t = a;
    s += t * b;
  }
  return s;
}

//@cse
double licm_local(double a, double b) {
  double s = 0.0;
  for (int i = 0; i < 100; ++i) {
    double t = a;
    s += t * b;
  }
  return s;
}

//@cse
double licm_guarded(double a, double b, int k) {
  double s = 0.0;
  for (int i = 0; i < 100; ++i) {
    s += (k ? a * b : 0.0);
  }
  return s;
}
