// Class-type constructors/destructors are unmodeled; every call must observe
// two side effects, including the constant-initialized Guard.
#include <cstdio>

#include "harness.h"
#include "non_trivial_decl.cpp.cse"

int main() {
  constructs = 0;
  const double a = sf_dce_default(3.0);
  checkInt("dce_constructs", constructs, 2);
  check("dce_value", a, 3.0);

  constructs = 0;
  const double b = ref_dce_default(3.0);
  checkInt("ref_dce_constructs", constructs, 2);
  check("ref_dce_value", b, 3.0);

  constructs = 0;
  const double c = sf_cleanup_const(4.0);
  checkInt("const_constructs", constructs, 2);
  check("const_value", c, 4.0);

  constructs = 0;
  const double d = ref_cleanup_const(4.0);
  checkInt("ref_const_constructs", constructs, 2);
  check("ref_const_value", d, 4.0);

  return finish("NON-TRIVIAL-DECL");
}
