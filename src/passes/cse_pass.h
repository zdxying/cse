#pragma once
#include <memory>

#include "pass.h"

namespace cse {

// CSE Pass: performs additional common subexpression elimination
// on the already-built DAG. Most CSE is done during IR building,
// but this pass handles cases across statement boundaries.
class CSEPass : public Pass {
 public:
  // `crossAliasable` is true for a function compiled without
  // CSEConfig::noAlias: distinct reference/pointer/unknown roots may alias, so
  // a write to one invalidates a read of another (AliasInfo::writeAffectsRead).
  // Defaults to that conservative answer; the pipeline passes false only
  // when CSEConfig::noAlias licenses it.
  explicit CSEPass(bool crossAliasable = true)
      : _crossAliasable(crossAliasable) {}
  std::string name() const override { return "CSE"; }
  void run(IRModule& module) override;
  bool crossesStatements() const override { return true; }

 private:
  bool _crossAliasable;
};

inline std::unique_ptr<Pass> createCSEPass(bool crossAliasable = true) {
  return std::make_unique<CSEPass>(crossAliasable);
}

}  // namespace cse
