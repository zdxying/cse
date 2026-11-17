#pragma once
#include <memory>
#include <string>

#include "pass.h"

namespace cse {

// Hoists loop-invariant subexpressions out of loops that remain after
// LoopUnroll (a runtime bound, more than 64 iterations, a body-local that
// cannot be inlined, or a loop with break/continue).
//
// A candidate must satisfy all of:
//   * deep referential transparency (`isReferentiallyTransparent`), so it may
//     be evaluated at a different point;
//   * no observable effect (`hasObservableEffect`), which also excludes an
//     assignment spelled as an expression;
//   * speculatable (`isSpeculatable`): the loop may execute zero times, so a
//     division by a non-constant or a memory access may not run early;
//   * it reads no name written anywhere in the loop (init/cond/update/body) and
//     no name declared inside the loop (a body local would leave the scope).
//
// The pass moves computation across statements, so it builds an AliasInfo and
// declares `crossesStatements()`. Only loops directly inside a Block are
// handled: a single-statement loop body has no preheader to hoist into.
class LICMPass : public Pass {
 public:
  std::string name() const override { return "LICM"; }
  void run(IRModule& module) override;
  bool crossesStatements() const override { return true; }
};

inline std::unique_ptr<Pass> createLICMPass() {
  return std::make_unique<LICMPass>();
}

}  // namespace cse
