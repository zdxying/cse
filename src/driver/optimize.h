#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../analysis/cost_model.h"
#include "../analysis/expansion.h"
#include "../config/cse_config.h"
#include "../passes/pipeline.h"

namespace cse::driver {

// The outcome of optimizing one //@cse region. Every region lands in exactly
// one bucket, so a caller can distinguish "optimized" from "legally unchanged"
// and from "could not read it".
enum class RegionOutcome {
  Optimized,           // parsed and regenerated (possibly legally unchanged)
  SkippedUnsupported,  // marked, but holds nothing this tool can model, or the
                       // optimized IR exceeds the expansion budget
  SkippedUnparseable,  // the frontend rejected the region
  AbortInternal,       // a non-frontend failure: an internal invariant broke
};

struct FunctionCost {
  std::string name;
  CostResult before;
  CostResult after;
};

// A plugin pass bound to a named pipeline stage. The factory is called once per
// optimized module, because a pass object is stateful and a region can contain
// several functions and struct methods.
struct StagePass {
  PipelineStage stage;
  std::function<std::unique_ptr<Pass>()> make;
};

// Everything the region driver needs from the caller. `stagePasses` is the only
// project-specific input: the core sequence comes from PipelineBuilder, and a
// project such as FreeLB adds its resolve pass here.
struct OptimizeOptions {
  CSEConfig config;
  bool enableRecombine = false;
  bool collectCost = false;
  bool verbose = false;
  bool dumpIR = false;
  bool verify = false;
  std::vector<StagePass> stagePasses;
  // Per-function expansion budget. A function whose optimized IR would exceed
  // it makes the whole region pass through unchanged and be reported as
  // SkippedUnsupported with a CSE-REGION-BUDGET reason (a legal no-op, exit 0).
  // The default is generous; a caller can lower it to bound pathological input.
  ExpansionBudget budget;
};

struct OptimizeResult {
  std::string code;
  CostResult costBefore;
  CostResult costAfter;
  std::vector<FunctionCost> functionCosts;
  RegionOutcome outcome = RegionOutcome::Optimized;
  // Human-readable explanation for the two skip outcomes; empty otherwise.
  std::string skipReason;
  // Invariant violations found by --verify (one string per offending pass,
  // prefixed with the function it happened in). Empty unless verify is on.
  std::vector<std::string> violations;
};

// Optimize one region of C++ source: Lexer -> Parser -> IRBuilder ->
// PipelineBuilder -> CodeGen. A region the frontend rejects propagates CSEError;
// a syntactically valid region holding nothing the frontend models returns
// SkippedUnsupported with the source in `code`, unchanged and explained in
// `skipReason`. That includes a region with a preprocessor directive (the AST
// has no node for one, so regeneration would delete the guard) and one mixing
// top-level construct categories, whose relative order ParseResult cannot
// express. The function itself performs no file I/O; `options.verbose` and
// `options.dumpIR` make the pipeline write pass progress to std::cerr and IR
// dumps to std::cout.
OptimizeResult optimizeRegion(const std::string& code,
                              const OptimizeOptions& options);

}  // namespace cse::driver
