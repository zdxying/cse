// A member call reads its receiver: no reuse across an impure write, still
// shared when no write interferes.
#include <cstdio>

#include "harness.h"
#include "member_receiver.cpp.cse"

static double call_cse(double (*fn)(Cell&), double omega) {
  Cell c;
  c.omega = omega;
  g_cell = &c;
  return fn(c);
}

static double call_licm(double (*fn)(Cell&, int), double omega, int n) {
  Cell c;
  c.omega = omega;
  g_cell = &c;
  return fn(c, n);
}

static double call_plain(double (*fn)(Cell&), double omega) {
  Cell c;
  c.omega = omega;
  return fn(c);
}

int main() {
  // a=2, touch() sets omega=10 and returns 1, b=10 -> 13.
  check("cse_sf", call_cse(sf_cse_receiver, 2.0), 13.0);
  check("cse_ref", call_cse(ref_cse_receiver, 2.0), 13.0);
  // (2+1) + (10+1) + (10+1) = 25.
  check("licm_sf", call_licm(sf_licm_receiver, 2.0, 3), 25.0);
  check("licm_ref", call_licm(ref_licm_receiver, 2.0, 3), 25.0);
  // (2+1) + (10+1) = 14.
  check("unroll_sf", call_cse(sf_unroll_receiver, 2.0), 14.0);
  check("unroll_ref", call_cse(ref_unroll_receiver, 2.0), 14.0);
  // No write between the calls: still shared.
  check("plain_sf", call_plain(sf_plain_receiver, 2.0), 4.0);
  check("plain_ref", call_plain(ref_plain_receiver, 2.0), 4.0);
  return finish("MEMBER-RECEIVER");
}
