// LoopTargetLocalize fixture: a reference parameter accumulated in a loop.
// The noAlias pass sweep includes this region; under the default CLI profile
// the pass fires before unrolling and turns the in-loop store into a private
// accumulator with one writeback.

//@cse
double sf_loop_acc(double& acc, int n) {
  for (int i = 0; i < n; ++i) {
    acc = acc + 1.0;
  }
  return acc;
}
double ref_loop_acc(double& acc, int n) {
  for (int i = 0; i < n; ++i) {
    acc = acc + 1.0;
  }
  return acc;
}

//@cse
double sf_loop_acc_two(double& acc, double& other, int n) {
  for (int i = 0; i < n; ++i) {
    acc += 2.0;
    other = other * 0.5;
  }
  return acc + other;
}
double ref_loop_acc_two(double& acc, double& other, int n) {
  for (int i = 0; i < n; ++i) {
    acc += 2.0;
    other = other * 0.5;
  }
  return acc + other;
}

// A non-self-update store is left alone (the pass must not rewrite it).
//@cse
double sf_loop_store(double& acc, int n) {
  for (int i = 0; i < n; ++i) {
    acc = 5.0;
  }
  return acc;
}
double ref_loop_store(double& acc, int n) {
  for (int i = 0; i < n; ++i) {
    acc = 5.0;
  }
  return acc;
}
