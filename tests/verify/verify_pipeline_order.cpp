// Library-level pin on the default pipeline's stage order.
//
// The order is a behavioural contract: LoopUnroll -> [AfterUnroll] ->
// constant-fold -> AlgebraicSimplify -> [AfterAlgebra] -> [BeforeReassociate] ->
// [Reassociate] -> LICM -> [BeforeCSE] -> CSE -> [ExprRecombine -> AlgebraicSimplify] ->
// [AfterCSE] -> [BeforeValueProp] -> value-prop -> dce -> [BeforeCleanup] ->
// Cleanup -> [BeforeEmit]. The named stages and the two floating-point gates
// (Reassociate and ExprRecombine both need allowFpReassoc) are reachable only
// through the library, so this verifier drives PipelineBuilder and the
// createDefault compatibility wrapper directly and compares the pass names
// exactly.
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_pipeline_order.cpp bin/libcse.a
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "config/cse_config.h"
#include "passes/pass.h"
#include "passes/pass_manager.h"
#include "passes/pipeline.h"

namespace {

class ProbePass : public cse::Pass {
 public:
  explicit ProbePass(std::string name) : _name(std::move(name)) {}
  std::string name() const override { return _name; }
  void run(cse::IRModule&) override {}

 private:
  std::string _name;
};

int failures = 0;

std::vector<std::string> namesOf(const cse::PassManager& pm) {
  std::vector<std::string> out;
  for (const auto& pass : pm.passes()) out.push_back(pass->name());
  return out;
}

std::string join(const std::vector<std::string>& v) {
  std::string out;
  for (size_t i = 0; i < v.size(); ++i) {
    if (i) out += ", ";
    out += v[i];
  }
  return out;
}

void expect(const char* what, const cse::PassManager& pm,
            const std::vector<std::string>& want) {
  const std::vector<std::string> got = namesOf(pm);
  const bool ok = got == want;
  if (!ok) failures++;
  std::printf("%-42s %s\n", what, ok ? "OK" : "FAIL");
  std::printf("      got:  %s\n", join(got).c_str());
  if (!ok) std::printf("      want: %s\n", join(want).c_str());
}

cse::CSEConfig aggressive() {
  cse::CSEConfig cfg;
  cfg.assumeNumericCommutative = true;
  cfg.assumeNumericAssociative = true;
  cfg.allowFpReassoc = true;
  cfg.allowUnsafeFpIdentities = true;
  return cfg;
}

}  // namespace

int main() {
  const cse::CSEConfig conservative;

  // a. Conservative CSEConfig, recombination off.
  expect("a. conservative",
         cse::PassManager::createDefault(conservative, false),
         {"LoopUnroll", "constant-fold", "AlgebraicSimplify", "LICM", "CSE",
          "value-prop", "dce", "Cleanup"});

  // b. Every numeric/FP licence on.
  expect("b. aggressive",
         cse::PassManager::createDefault(aggressive(), false),
         {"LoopUnroll", "constant-fold", "AlgebraicSimplify", "Reassociate",
          "LICM", "CSE", "value-prop", "dce", "Cleanup"});

  // c. Aggressive plus recombination: the factor extraction and its follow-up
  //    algebraic pass sit between CSE and value propagation.
  expect("c. aggressive + recombine",
         cse::PassManager::createDefault(aggressive(), true),
         {"LoopUnroll", "constant-fold", "AlgebraicSimplify", "Reassociate",
          "LICM", "CSE", "ExprRecombine", "AlgebraicSimplify", "value-prop",
          "dce", "Cleanup"});

  // d. The two plugin slots land after LoopUnroll and after the first
  //    AlgebraicSimplify respectively.
  expect("d. plugin slots",
         cse::PassManager::createDefault(
             conservative, false,
             std::make_unique<ProbePass>("ResolveProbe"),
             std::make_unique<ProbePass>("PostAlgebraProbe")),
         {"LoopUnroll", "ResolveProbe", "constant-fold", "AlgebraicSimplify",
          "PostAlgebraProbe", "LICM", "CSE", "value-prop", "dce", "Cleanup"});

  // e. Commutativity/associativity without allowFpReassoc: neither stage that
  //    changes FP rounding may be wired in, even when recombination is asked
  //    for.
  cse::CSEConfig noReassoc = aggressive();
  noReassoc.allowFpReassoc = false;
  expect("e. no allowFpReassoc gate",
         cse::PassManager::createDefault(noReassoc, true),
         {"LoopUnroll", "constant-fold", "AlgebraicSimplify", "LICM", "CSE",
          "value-prop", "dce", "Cleanup"});

  // f. Named stages: BeforeCSE lands after Reassociate and before CSE; BeforeEmit
  //    lands after Cleanup.
  cse::PipelineBuilder recombineBuilder(aggressive(), true);
  recombineBuilder
      .insert(cse::PipelineStage::BeforeCSE,
              std::make_unique<ProbePass>("BeforeCSEProbe"))
      .insert(cse::PipelineStage::BeforeEmit,
              std::make_unique<ProbePass>("EmitProbe"));
  expect("f. insert at BeforeCSE + BeforeEmit", recombineBuilder.build(),
         {"LoopUnroll", "constant-fold", "AlgebraicSimplify", "Reassociate",
          "LICM", "BeforeCSEProbe", "CSE", "ExprRecombine",
          "AlgebraicSimplify", "value-prop", "dce", "Cleanup", "EmitProbe"});

  // g. Two passes at the same stage run in insertion order, after LoopUnroll.
  cse::PipelineBuilder unrollBuilder(conservative, false);
  unrollBuilder.insert(cse::PipelineStage::AfterUnroll,
                       std::make_unique<ProbePass>("A"))
      .insert(cse::PipelineStage::AfterUnroll,
              std::make_unique<ProbePass>("B"));
  expect("g. same-stage insertion order", unrollBuilder.build(),
         {"LoopUnroll", "A", "B", "constant-fold", "AlgebraicSimplify",
          "LICM", "CSE", "value-prop", "dce", "Cleanup"});

  // h. AfterCSE lands after the recombination block and before value propagation.
  cse::PipelineBuilder afterCseBuilder(aggressive(), true);
  afterCseBuilder.insert(cse::PipelineStage::AfterCSE,
                         std::make_unique<ProbePass>("AfterCSEProbe"));
  expect("h. insert at AfterCSE", afterCseBuilder.build(),
         {"LoopUnroll", "constant-fold", "AlgebraicSimplify", "Reassociate",
          "LICM", "CSE", "ExprRecombine", "AlgebraicSimplify", "AfterCSEProbe",
          "value-prop", "dce", "Cleanup"});

  // i. The noAlias licence wires the loop target-localization pass before
  //    LoopUnroll; all other defaults stay unchanged.
  cse::CSEConfig noAlias = conservative;
  noAlias.noAlias = true;
  expect("i. conservative + noAlias",
         cse::PassManager::createDefault(noAlias, false),
         {"LoopTargetLocalize", "LoopUnroll", "constant-fold",
          "AlgebraicSimplify", "ReadMaterialize", "LICM", "CSE",
          "value-prop", "dce", "Cleanup"});

  std::printf(failures == 0 ? "\nALL PIPELINE-ORDER CHECKS PASSED\n"
                            : "\n%d PIPELINE-ORDER CHECK(S) FAILED\n",
              failures);
  return failures == 0 ? 0 : 1;
}
