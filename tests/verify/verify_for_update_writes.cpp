// Value-level oracle for the `for`-update write set.
//
// The builder normalizes `a[i]++` / `s.f++` in the update slot into
// `updateOp` + the lvalue operand, so no DAG Inc node exists for the write.
// The write set now records the lvalue's location (ir/location.cpp) and the
// builder prescan marks its root written (lower/ir_builder.cpp). Without either,
// CSE hoisted a load across the loop and ValueProp inlined an initializer
// across the mutation.
//
// The twins come from tests/fixtures/for_update_writes.cpp; this verifier is
// built once per profile (default and -s) against that profile's generated
// header, so the default profile -- the one the FreeLB CLI actually uses -- is
// covered, not only -s.
//
// Build: g++ -std=c++17 -O2 -I<profile-dir> tests/verify/verify_for_update_writes.cpp
#include <cstdio>

#include "for_update_writes.cpp.cse"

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
  same("element postfix update keeps the pre-loop value", sf_forupd_element(),
       ref_forupd_element());
  same("member postfix update keeps the initializer", sf_forupd_member(),
       ref_forupd_member());

  if (failures == 0) {
    std::printf("ALL FOR-UPDATE-WRITE CHECKS PASSED\n");
    return 0;
  }
  std::printf("%d FOR-UPDATE-WRITE CHECK(S) FAILED\n", failures);
  return 1;
}
