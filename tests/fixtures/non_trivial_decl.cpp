// Guard's constructors/destructors update `constructs`; the IR models neither,
// so DCE, Cleanup and ValueProp must keep the declarations.
int constructs = 0;

struct Guard {
  double v;
  Guard() : v(0.0) { ++constructs; }
  Guard(double x) : v(x) { ++constructs; }
  ~Guard() { ++constructs; }
};

//@cse
double sf_dce_default(double x) {
  Guard g;
  return x;
}

double ref_dce_default(double x) {
  Guard g;
  return x;
}

//@cse
double sf_cleanup_const(double x) {
  Guard g = 1.0;
  return x;
}

double ref_cleanup_const(double x) {
  Guard g = 1.0;
  return x;
}
