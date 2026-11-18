// Differential check that an unrolled counter keeps its declared type.
//
// tests/fixtures/loop_counter_kind.cpp holds a `//@cse`-marked `sf_` function
// and an unmarked `ref_` twin for each case. The defect this guards against --
// substituting an integer literal for a `double`, `float` or `unsigned`
// counter -- changes the value silently and keeps the FLOP count almost
// identical (`4/i` vs `4/2` is still one division), so only the values can see
// it. The fractional start/bound controls pin that the counted-loop guards
// still refuse those loops.
#include <cmath>
#include <cstdio>

#include "loop_counter_kind.cpp.cse"
#include "harness.h"

int main() {
  checkNear("double_counter", sf_double_counter(), ref_double_counter());
  checkNear("unsigned_counter", sf_unsigned_counter(), ref_unsigned_counter());
  checkNear("float_counter", sf_float_counter(), ref_float_counter());
  checkNear("double_auto_local", sf_double_auto_local(),
            ref_double_auto_local());
  checkNear("size_t_counter", sf_size_t_counter(), ref_size_t_counter());
  checkNear("unsigned_compare", sf_unsigned_compare(), ref_unsigned_compare());
  checkNear("auto_counter", sf_auto_counter(), ref_auto_counter());
  checkNear("fractional_start", sf_fractional_start(), ref_fractional_start());
  checkNear("fractional_bound", sf_fractional_bound(), ref_fractional_bound());

  return finish("LOOP-COUNTER-KIND");
}
