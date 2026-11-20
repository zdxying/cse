// Value-level oracle for the scope of CSEConfig::noAlias.
//
// The licence separates distinct *parameters*. It does not license reusing a
// load across a write through a local pointer/array the function created, or
// across a global write when the caller may have passed that global's address.
// The old implementation disabled cross-root interference for every root under
// noAlias, silently miscompiling all three shapes below in the default profile.
//
// The twins come from tests/fixtures/noalias_scope.cpp. This verifier runs in
// both the default and -s profiles; the default profile is the one the FreeLB
// CLI uses and the one where the bug fired.
//
// Build: g++ -std=c++17 -O2 -I<profile-dir> tests/verify/verify_noalias_scope.cpp
#include <cstdio>

#include "noalias_scope.cpp.cse"

namespace {

int failures = 0;

void same(const char* what, double got, double want) {
  if (got != want) {
    ++failures;
    std::printf("FAIL  %s: got %.17g, want %.17g\n", what, got, want);
  } else {
    std::printf("ok    %s (%.17g)\n", what, got);
  }
}

}  // namespace

int main() {
  same("local array + local pointer", sf_local_alias(), ref_local_alias());

  {
    double got_buf[1] = {0.0};
    double want_buf[1] = {0.0};
    same("local pointer copy of a parameter",
         sf_param_alias(got_buf, 10.0), ref_param_alias(want_buf, 10.0));
  }

  {
    // The caller passes the global's own address, so the write between the two
    // reads changes what the parameter observes.
    g_state = 0.0;
    const double got = sf_global_write(&g_state);
    g_state = 0.0;
    const double want = ref_global_write(&g_state);
    same("global write reaches a parameter read", got, want);
  }

  if (failures == 0) {
    std::printf("ALL NOALIAS-SCOPE CHECKS PASSED\n");
    return 0;
  }
  std::printf("%d NOALIAS-SCOPE CHECK(S) FAILED\n", failures);
  return 1;
}
