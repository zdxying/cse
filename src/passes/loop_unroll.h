#pragma once
#include <memory>

#include "pass.h"

namespace cse {

// Loop Unrolling Pass
// Expands canonical counted loops of the form
//   for (i = 0; i < N; ++i) { body }
// into N copies of the body with the loop variable replaced by a constant.
// Required so that cross-statement CSE can see the individual iterations.
class LoopUnrollPass : public Pass {
 public:
  explicit LoopUnrollPass(int maxUnroll = 64, bool crossAliasable = true)
      : _maxUnroll(maxUnroll), _crossAliasable(crossAliasable) {}

  std::string name() const override { return "LoopUnroll"; }
  void run(IRModule& module) override;

  // Unrolling replicates the body: an impure call or an increment inside the
  // loop becomes one per iteration, so the effect count legitimately grows.
  bool preservesEffects() const override { return false; }
  bool crossesStatements() const override { return true; }

 private:
  int _maxUnroll;
  bool _crossAliasable;
};

inline std::unique_ptr<Pass> createLoopUnrollPass(int maxUnroll = 64,
                                                  bool crossAliasable = true) {
  return std::make_unique<LoopUnrollPass>(maxUnroll, crossAliasable);
}

}  // namespace cse
