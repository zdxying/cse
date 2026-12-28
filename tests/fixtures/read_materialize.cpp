// ReadMaterialize fixture: a read-only array load after a store through
// another parameter. Under noAlias the pass hoists the load before the store;
// the pass-contract noAlias sweep uses it to require the pass to fire.

//@cse
double sf_read_hoist(const double* a, double* out) {
  out[0] = 1.0;
  double x = a[0];
  out[1] = 2.0;
  double y = a[1];
  return x + y + out[0] + out[1];
}
double ref_read_hoist(const double* a, double* out) {
  out[0] = 1.0;
  double x = a[0];
  out[1] = 2.0;
  double y = a[1];
  return x + y + out[0] + out[1];
}
