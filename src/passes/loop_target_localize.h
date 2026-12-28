#pragma once
#include <memory>
#include <string>

#include "../config/cse_config.h"
#include "pass.h"

namespace cse {

// Localizes a loop's in-place updates of an aliasable parameter root into a
// private scalar/lane accumulator.
//
// Patterns like `for (...) { x = x + e; }` or `for (...) { u[i] = u[i] + e; }`
// where `x` / `u` is a reference parameter keep the accumulator in memory on
// every iteration: downstream C++ compilers must assume a store through the
// reference could alias the loop's other reads. The pass inserts a private
// local before the loop, rewrites the updates to it, and writes it back once
// after the loop, preserving the original floating-point operation order.
//
// The pass is wired only when CSEConfig::noAlias is in force (distinct
// parameters do not alias); every other read in the loop must be provably
// unrelated to the written target. Unsupported loops are left untouched.
class LoopTargetLocalizePass : public Pass {
 public:
  explicit LoopTargetLocalizePass(const CSEConfig& config,
                                  bool crossAliasable = true)
      : _config(config), _crossAliasable(crossAliasable) {}

  std::string name() const override { return "LoopTargetLocalize"; }
  void run(IRModule& module) override;
  bool crossesStatements() const override { return true; }

 private:
  CSEConfig _config;
  bool _crossAliasable;
};

inline std::unique_ptr<Pass> createLoopTargetLocalizePass(
    const CSEConfig& config, bool crossAliasable = true) {
  return std::make_unique<LoopTargetLocalizePass>(config, crossAliasable);
}

}  // namespace cse
