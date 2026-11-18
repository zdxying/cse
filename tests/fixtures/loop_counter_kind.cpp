#include <cstddef>
// A counted loop's substituted counter value must have the declared type.
//
// The unroller recognized `for (i = start; i < bound; ++i)` from the start and
// bound values alone, then replaced every read of `i` with an integer literal
// whatever the declaration said. Two silent miscompiles followed:
//
//   * `for (double i = 2; i < 4; ++i) s += 4 / i;` is 4.0/2 + 4.0/3
//     (= 3.33...); the substituted `4 / 2` and `4 / 3` are integer divisions
//     (2 + 1 = 3).
//   * an `unsigned` counter wraps: `(double)(i - 5)` is ~4.29e9, while the
//     substituted `(double)(0 - 5)` is -5. (`5u` is outside the frontend's
//     literal subset; `i - 5` has the same unsigned arithmetic.)
//
// The fix substitutes a value of the declaration's type -- a cast for every
// fundamental type spelled other than `int` -- in the slots where the type can
// change the value (arithmetic operands). Indices, call arguments, comparisons
// and assignments keep a plain integer: the value is the same there, and the
// generated FreeLB headers must stay parseable as numbers (`cell[0]`,
// `if (i == 0)`). A typedef-named counter (`size_t`) keeps plain integers
// everywhere, because the emitted region does not declare the typedef; a body
// that subtracts from such a counter is the remaining gap.
//
// The last two functions are controls: a fractional start or bound is not a
// counted loop, so each must stay a loop.
//
// tests/verify/verify_loop_counter_kind.cpp compares every `sf_` with its
// unmarked `ref_` twin; the cost pin shows the counted loops actually unrolled.

// 1. double counter: `4 / i` is floating division
//@cse
double sf_double_counter() {
  double s = 0;
  for (double i = 2; i < 4; ++i) s += 4 / i;
  return s;
}
double ref_double_counter() {
  double s = 0;
  for (double i = 2; i < 4; ++i) s += 4 / i;
  return s;
}

// 2. unsigned counter: `i - 5` wraps to a huge unsigned value, not -5
//@cse
double sf_unsigned_counter() {
  double s = 0;
  for (unsigned int i = 0; i < 3; ++i) s += (double)(i - 5);
  return s;
}
double ref_unsigned_counter() {
  double s = 0;
  for (unsigned int i = 0; i < 3; ++i) s += (double)(i - 5);
  return s;
}

// 3. float counter: the division and the accumulation are float arithmetic.
//    Accumulating in `float` keeps the unrolled sum bit-identical to the loop
//    (an int substitution would make `4 / 3` an integer division, 3.0 total).
//@cse
double sf_float_counter() {
  float s = 0;
  for (float i = 2; i < 4; ++i) s += 4 / i;
  return s;
}
double ref_float_counter() {
  float s = 0;
  for (float i = 2; i < 4; ++i) s += 4 / i;
  return s;
}

// 3b. `auto` local in the body: its type is deduced from the counter, so the
//     substituted initializer must stay `double`, not become an int.
//@cse
double sf_double_auto_local() {
  double s = 0;
  for (double i = 2; i < 4; ++i) {
    auto t = i;
    s += 4 / t;
  }
  return s;
}
double ref_double_auto_local() {
  double s = 0;
  for (double i = 2; i < 4; ++i) {
    auto t = i;
    s += 4 / t;
  }
  return s;
}

// 3c. A standard unsigned typedef (`size_t`) keeps its wrapped arithmetic.
//@cse
double sf_size_t_counter() {
  double s = 0;
  for (size_t i = 0; i < 3; ++i) s += (double)(i - 5);
  return s;
}
double ref_size_t_counter() {
  double s = 0;
  for (size_t i = 0; i < 3; ++i) s += (double)(i - 5);
  return s;
}

// 3d. control: unsigned compared with a negative constant must stay a loop;
//     plain integer substitution would flip `i < -1` from false to true.
//@cse
double sf_unsigned_compare() {
  double s = 0;
  for (unsigned int i = 0; i < 3; ++i) s += (i < -1) ? 1.0 : 0.0;
  return s;
}
double ref_unsigned_compare() {
  double s = 0;
  for (unsigned int i = 0; i < 3; ++i) s += (i < -1) ? 1.0 : 0.0;
  return s;
}

// 4. control: `auto` from an unsuffixed integer is an int counter, and keeps
//    integer division
//@cse
double sf_auto_counter() {
  double s = 0;
  for (auto i = 2; i < 5; ++i) s += 4 / i;
  return s;
}
double ref_auto_counter() {
  double s = 0;
  for (auto i = 2; i < 5; ++i) s += 4 / i;
  return s;
}

// 5. control: a fractional start is not a counted loop (0.5, 1.5, 2.5)
//@cse
double sf_fractional_start() {
  double s = 0;
  for (double i = 0.5; i < 3; ++i) s += i;
  return s;
}
double ref_fractional_start() {
  double s = 0;
  for (double i = 0.5; i < 3; ++i) s += i;
  return s;
}

// 6. control: `i < 4.5` runs five iterations (0 + 1 + 2 + 3 + 4)
//@cse
double sf_fractional_bound() {
  double s = 0;
  for (int i = 0; i < 4.5; ++i) s += i;
  return s;
}
double ref_fractional_bound() {
  double s = 0;
  for (int i = 0; i < 4.5; ++i) s += i;
  return s;
}
