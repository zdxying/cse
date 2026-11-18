// Differential check for the alias-class fixes in the generic/safe profile.
//
// tests/fixtures/ref_typedef_alias.cpp pairs every optimized `sf_` with an
// untouched `ref_` twin whose body is identical. The verifier calls each with
// arguments that name the *same* object (the case a reference typedef hides),
// so sharing a read across a write through the sibling changes the value.
//
// The pointer case writes through `q[0]` between two `p[0]` reads with `p == q`;
// the store case observes the referent after the call, because a deleted store
// leaves it untouched.
#include <cstdio>
#include <initializer_list>

#include "harness.h"
#include "ref_typedef_alias.cpp.cse"

namespace {

void checkScalarAlias(const char* name, double (*sf)(double&, const double&),
                      double (*ref)(double&, const double&)) {
  for (double v : {0.0, 1.0, 2.5, -3.25}) {
    double a = v, b = v;  // both calls must see the same initial value
    checkNear(name, sf(a, a), ref(b, b));
  }
}

void checkRefAlias(const char* name, double (*sf)(double&, double&),
                   double (*ref)(double&, double&)) {
  for (double v : {0.0, 1.0, 2.5, -3.25}) {
    double a = v, b = v;  // both calls must see the same initial value
    checkNear(name, sf(a, a), ref(b, b));
  }
}

void checkPtrAlias(const char* name, double (*sf)(double*, double*),
                   double (*ref)(double*, double*)) {
  for (double v : {0.0, 2.5, -3.25}) {
    double a[1] = {v};
    double b[1] = {v};
    checkNear(name, sf(a, a), ref(b, b));
  }
}

}  // namespace

int main() {
  checkScalarAlias("ref_scalar", sf_ref_scalar, ref_ref_scalar);
  checkRefAlias("typedef_ref", sf_typedef_ref, ref_typedef_ref);
  checkPtrAlias("typedef_ptr", sf_typedef_ptr, ref_typedef_ptr);

  for (double v : {0.0, 1.0, 2.5, -3.25}) {
    double a = v, b = v;
    checkNear("ref_vp", sf_ref_vp(a, a), ref_ref_vp(b, b));
  }
  for (double v : {0.0, 2.5, -3.25}) {
    double a = v, b = v;
    checkNear("ref_local", sf_ref_local(a), ref_ref_local(b));
  }

  for (int n : {0, 1, 2, 4}) {
    for (double v : {0.5, 2.5}) {
      double a = v, b = v;
      checkNear("ref_licm", sf_ref_licm(a, a, n), ref_ref_licm(b, b, n));
    }
  }

  for (double v : {0.0, 1.0, 2.5, -3.25}) {
    double a = v, b = v;
    checkNear("ref_unroll", sf_ref_unroll(a, a), ref_ref_unroll(b, b));
  }

  double a = 100.0, b = 100.0;
  sf_ref_store(a);
  ref_ref_store(b);
  checkNear("ref_store referent", a, b);
  checkNear("ref_store value", a, 1.0);

  return finish("ALIAS-CLASS");
}
