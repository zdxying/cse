#pragma once
#include <memory>
#include "pass.h"

namespace cse {

class ValuePropPass : public Pass {
 public:
  explicit ValuePropPass(bool crossAliasable = true)
      : _crossAliasable(crossAliasable) {}
  std::string name() const override { return "value-prop"; }
  void run(IRModule& module) override;
  bool crossesStatements() const override { return true; }

 private:
  bool _crossAliasable;
};

inline std::unique_ptr<Pass> createValuePropPass(bool crossAliasable = true) {
  return std::make_unique<ValuePropPass>(crossAliasable);
}

}  // namespace cse
