#pragma once
#include <map>
#include <memory>
#include <vector>

#include "../config/cse_config.h"
#include "pass_manager.h"
#include "pass.h"

namespace cse {

// Named insertion points in the default optimization pipeline. The base
// sequence lives in pipeline.cpp; a stage exists even when the optional core
// pass next to it is gated off, so plugins no longer depend on positional
// arguments.
enum class PipelineStage {
  AfterUnroll,        // after LoopUnroll, before ConstantFold
  AfterAlgebra,       // after the first AlgebraicSimplify
  BeforeReassociate,  // after post-algebra, before Reassociate/BeforeCSE
  BeforeCSE,          // after Reassociate (if enabled), before CSE
  AfterCSE,           // after CSE and the optional ExprRecombine block
  BeforeValueProp,    // after CSE/recombine, before ValueProp
  BeforeCleanup,      // after DCE, before Cleanup
  BeforeEmit,         // after Cleanup
};

// Builds the default pass pipeline with plugin passes inserted at named stages.
// Replaces the two positional slots of PassManager::createDefault, which is now
// a compatibility wrapper around this builder.
class PipelineBuilder {
 public:
  PipelineBuilder(const CSEConfig& config, bool enableRecombine = false);

  // Appends `pass` at `stage` and returns *this. Several inserts at the same
  // stage run in insertion order; a null pass is ignored.
  PipelineBuilder& insert(PipelineStage stage, std::unique_ptr<Pass> pass);

  // Emits the base sequence with every inserted pass in place, then clears the
  // builder. The builder is consumed: call build() once.
  PassManager build();

 private:
  struct Step {
    bool gap;
    PipelineStage stage;
    std::unique_ptr<Pass> pass;
  };
  std::vector<Step> _steps;
  std::map<PipelineStage, std::vector<std::unique_ptr<Pass>>> _inserted;
};

}  // namespace cse
