// The `-s` profile sets simplifyBraceInit=false; a region using `T{...}` must
// still optimize (the type is preserved as a cast), not be passed through.
#include <cstdio>

#include "brace_init.cpp.cse"
#include "harness.h"

int main() {
  // acc = a * 2, then n additions of a.
  check("brace_init(1.5,3)", sf_brace_init(1.5, 3u), 1.5 * 5.0);
  check("brace_init(2,0)", sf_brace_init(2.0, 0u), 4.0);
  check("brace_init(2,2)", sf_brace_init(2.0, 2u), 8.0);
  check("brace_init_twin", sf_brace_init(3.25, 4u), ref_brace_init(3.25, 4u));
  return finish("BRACE-INIT");
}
