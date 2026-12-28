#pragma once
#include <memory>
#include <string>

#include "../config/cse_config.h"
#include "pass.h"

namespace cse {

// Materializes pure ArrayAccess loads from read-only roots before aliasable
// stores in a straight-line statement run.
//
// Downstream C++ compilers must assume a store through a reference/pointer
// parameter could alias every other root, so a sequence like
//   out[0] = ...; x = in[0];
// keeps `in[0]` after the store and re-resolves the array base at every use.
// Under CSEConfig::noAlias the store to one parameter cannot alias a read from
// a different parameter: the pass hoists those reads into private locals at
// the start of the run, preserving their first-occurrence order and leaving
// the original evaluation order for every non-read expression.
//
// The pass is wired only when noAlias is in force; runs containing calls,
// divisions/modulo, observable effects, control flow, writes to the load's own
// root, or reads of names declared inside the run are left untouched. Loads in
// guarded positions (ternary arms, right side of `&&`/`||`) are never hoisted:
// a memory access is not speculatable and may fault.
class ReadMaterializePass : public Pass {
 public:
  explicit ReadMaterializePass(const CSEConfig& config,
                               bool crossAliasable = true)
      : _crossAliasable(crossAliasable) {
    (void)config;
  }

  std::string name() const override { return "ReadMaterialize"; }
  void run(IRModule& module) override;
  bool crossesStatements() const override { return true; }

 private:
  bool _crossAliasable;
};

inline std::unique_ptr<Pass> createReadMaterializePass(
    const CSEConfig& config, bool crossAliasable = true) {
  return std::make_unique<ReadMaterializePass>(config, crossAliasable);
}

}  // namespace cse
