#pragma once
#include <string>

namespace cse {

class IRModule;

// Base class for all optimization passes.
// Passes mutate an IRModule (DAG nodes + structured statements) in place; the
// default pipeline's order and per-stage gating live in
// PipelineBuilder (passes/pipeline.cpp).
class Pass {
 public:
  virtual ~Pass() = default;
  virtual std::string name() const = 0;
  virtual void run(IRModule& module) = 0;

  // Does this pass preserve the program's observable effects exactly -- the
  // same impure calls and increments/decrements, the same number of times?
  // (analysis/effects.h). True for every pass except loop unrolling, which
  // replicates the body, so an impure call inside the loop becomes one call per
  // iteration. Consumed by the effect-preservation check in
  // PassManager::runAll and reported by the pass-contract oracle.
  virtual bool preservesEffects() const { return true; }

  // Does this pass reuse computation *across* statements? If yes, it must
  // consult the write set (AliasInfo::build, src/ir/location.h) on entry:
  // variables are interned by name, so two identical subexpressions around a
  // store are the *same* node, and reusing one across the store is a
  // miscompile. The pass-contract oracle pins the default-pipeline passes that
  // declare this; plugin passes are pinned by their own verifiers.
  virtual bool crossesStatements() const { return false; }
};

}  // namespace cse
