#include "pipeline.h"

#include <utility>

#include "algebraic_simplify.h"
#include "cleanup.h"
#include "constant_fold.h"
#include "cse_pass.h"
#include "dce.h"
#include "expr_recomb.h"
#include "licm.h"
#include "loop_target_localize.h"
#include "loop_unroll.h"
#include "read_materialize.h"
#include "reassociate.h"
#include "value_prop.h"

namespace cse {

PipelineBuilder::PipelineBuilder(const CSEConfig& config, bool enableRecombine) {
  const bool comm = config.assumeNumericCommutative;
  const bool assoc = config.assumeNumericAssociative;
  const bool unsafeIdent = config.allowUnsafeFpIdentities;
  // Without the caller's no-alias promise, reference/pointer/unknown roots may
  // denote one another; the passes that compare a read against a write set have
  // to treat them as such (ir/location.h).
  const bool crossAliasable = !config.noAlias;

  auto base = [this](std::unique_ptr<Pass> pass) {
    // `stage` is meaningful only on a gap step.
    _steps.push_back(
        Step{/*gap=*/false, PipelineStage::AfterUnroll, std::move(pass)});
  };
  auto gap = [this](PipelineStage stage) {
    _steps.push_back(Step{/*gap=*/true, stage, nullptr});
  };

  // Localize loop-carried reference updates before unrolling: the pass needs
  // the loop structure and only fires under the noAlias licence.
  if (!crossAliasable) {
    base(createLoopTargetLocalizePass(config, crossAliasable));
  }
  base(createLoopUnrollPass(64, crossAliasable));
  gap(PipelineStage::AfterUnroll);
  base(createConstantFoldPass());
  base(createAlgebraicSimplifyPass(comm, assoc, unsafeIdent,
                                   config.allowFpReassoc,
                                   config.assumeFloatOperands));
  gap(PipelineStage::AfterAlgebra);
  if (!crossAliasable) {
    base(createReadMaterializePass(config, crossAliasable));
  }
  gap(PipelineStage::BeforeReassociate);
  // Additive reassociation may change floating-point results, so it additionally
  // requires allowFpReassoc.
  if (assoc && config.allowFpReassoc) {
    base(createReassociatePass());
  }
  // Hoist what is invariant in a loop that survived unrolling, after the
  // algebraic form has settled and before CSE can share the hoisted temporary.
  base(createLICMPass(crossAliasable));
  gap(PipelineStage::BeforeCSE);
  base(createCSEPass(crossAliasable));
  // Factoring a common multiplicand out of a sum is a floating-point regrouping
  // (`a*x + a*y -> a*(x+y)` rounds differently), so like Reassociate it requires
  // allowFpReassoc. Division is excluded separately inside the pass.
  if (enableRecombine && config.allowFpReassoc) {
    base(createExprRecombinePass(comm));
    base(createAlgebraicSimplifyPass(comm, assoc, unsafeIdent,
                                     config.allowFpReassoc,
                                     config.assumeFloatOperands));
  }
  gap(PipelineStage::AfterCSE);
  gap(PipelineStage::BeforeValueProp);
  base(createValuePropPass(crossAliasable));
  base(createDCEPass());
  gap(PipelineStage::BeforeCleanup);
  // The chained-additive merge drops a leading zero, so it carries the same
  // signed-zero licence as `x + 0 -> x`.
  base(createCleanupPass(unsafeIdent));
  gap(PipelineStage::BeforeEmit);
}

PipelineBuilder& PipelineBuilder::insert(PipelineStage stage,
                                         std::unique_ptr<Pass> pass) {
  if (pass) {
    _inserted[stage].push_back(std::move(pass));
  }
  return *this;
}

PassManager PipelineBuilder::build() {
  PassManager pm;
  for (auto& step : _steps) {
    if (!step.gap) {
      pm.addPass(std::move(step.pass));
      continue;
    }
    auto it = _inserted.find(step.stage);
    if (it == _inserted.end()) continue;
    for (auto& pass : it->second) pm.addPass(std::move(pass));
  }
  _steps.clear();
  _inserted.clear();
  return pm;
}

}  // namespace cse
