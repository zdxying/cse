// Twins for the scope of CSEConfig::noAlias.
//
// The licence is documented as "distinct pointer/array *parameters* do not
// alias". It does not cover an alias the function creates itself:
//
//   sf_local_alias     `double* p = arr;` is an alias between two locals.
//   sf_param_alias     `double* q = p;` is a local copy of a parameter.
//   sf_global_write    the caller may pass the address of `g_state`, so a write
//                      to the global can change what a parameter reads.
//
// Under the old implementation `noAlias` disabled cross-root interference for
// every root, so a load was reused across the write (6->2, 30->20, 5->0). The
// licence now separates only distinct parameters; a local pointer/array write
// and a global write still reach a parameter read.
//
// The loops/functions terminate and the scalar parameter twins are usable by
// gen_twin_main; the pointer/global cases are called explicitly by
// verify_noalias_scope.cpp.

double g_state = 0.0;

//@cse
double sf_local_alias() {
  double arr[2];
  arr[0] = 1.0;
  arr[1] = 2.0;
  double* p = arr;
  double t = p[0];
  arr[0] = 5.0;
  double u = p[0];
  return t + u;
}

double ref_local_alias() {
  double arr[2];
  arr[0] = 1.0;
  arr[1] = 2.0;
  double* p = arr;
  double t = p[0];
  arr[0] = 5.0;
  double u = p[0];
  return t + u;
}

//@cse
double sf_param_alias(double* p, double b) {
  double* q = p;
  q[0] = 1.0;
  double s = p[0] * b;
  q[0] = 2.0;
  double t = p[0] * b;
  return s + t;
}

double ref_param_alias(double* p, double b) {
  double* q = p;
  q[0] = 1.0;
  double s = p[0] * b;
  q[0] = 2.0;
  double t = p[0] * b;
  return s + t;
}

//@cse
double sf_global_write(double* p) {
  double t = p[0];
  g_state = 5.0;
  double u = p[0];
  return t + u;
}

double ref_global_write(double* p) {
  double t = p[0];
  g_state = 5.0;
  double u = p[0];
  return t + u;
}
