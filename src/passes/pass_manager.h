#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../analysis/expansion.h"
#include "../config/cse_config.h"
#include "pass.h"

namespace cse {

class PassManager {
 public:
  PassManager() = default;

  // Add a pass (takes ownership)
  void addPass(std::unique_ptr<Pass> pass);

  // Run all passes in order. If `verbose`, print each pass name to stderr. If
  // `dumpIR`, print a structural dump of the module (input, then after each
  // pass) to stdout -- the tool for locating which pass changed something.
  void runAll(IRModule& module, bool verbose = false, bool dumpIR = false);

  // The passes in order. Exposed so the idempotence oracle can exercise each
  // pass in isolation (see tests/verify/verify_ir_idempotence.cpp).
  const std::vector<std::unique_ptr<Pass>>& passes() const { return _passes; }

  // Turn on effect-preservation checking: before and after each pass, count the
  // module's observable effects (impure calls, increments/decrements) and record
  // a violation when one is dropped, or added by a pass that declares
  // preservesEffects(). Off by default; the driver's --verify and the effect
  // oracle turn it on.
  void setCheckEffects(bool on) { _checkEffects = on; }

  // Violations found by the effect check, one string per failing check per pass.
  // Empty when checking is off or every effect was preserved in order.
  const std::vector<std::string>& effectViolations() const {
    return _effectViolations;
  }

  // Expansion budget: when set, every pass is followed by a saturating
  // measurement and the run stops at the first violation. The driver enables
  // this per region; the pass-contract and idempotence oracles drive
  // PassManager directly and keep the historical unbounded behaviour.
  void setBudget(const ExpansionBudget& budget) {
    _budget = budget;
    _checkBudget = true;
  }
  bool budgetExceeded() const { return _budgetExceeded; }
  const std::string& budgetDetail() const { return _budgetDetail; }

  // Create a default pass pipeline.
  // config: semantic/safety settings (algebraic assumptions, purity, aliasing).
  // enableRecombine: whether to enable expression recombination
  // resolvePass: optional project-specific pass run after loop unrolling and
  //              before constant folding/algebraic simplification (e.g.
  //              resolving project intrinsics to constants).
  // postAlgebraPass: optional project-specific pass run after algebraic
  //              simplification and before reassociation/CSE (e.g. propagating
  //              straight-line counters introduced by loop unrolling).
  //
  // The two pass arguments are a compatibility wrapper: this function builds a
  // PipelineBuilder and inserts them at PipelineStage::AfterUnroll and
  // ::AfterAlgebra. New plugin code should use PipelineBuilder directly to
  // reach any named stage (see passes/pipeline.h).
  static PassManager createDefault(const CSEConfig& config,
                                   bool enableRecombine = false,
                                   std::unique_ptr<Pass> resolvePass = nullptr,
                                   std::unique_ptr<Pass> postAlgebraPass = nullptr);

 private:
  std::vector<std::unique_ptr<Pass>> _passes;
  bool _checkEffects = false;
  std::vector<std::string> _effectViolations;
  bool _checkBudget = false;
  bool _budgetExceeded = false;
  std::string _budgetDetail;
  ExpansionBudget _budget;
};

}  // namespace cse
