// Library-level contract for the region driver.
//
// The driver is the core's embeddable entry point: it owns the
// parse -> IR -> pipeline -> emit orchestration that used to live in the
// FreeLB CLI. These checks pin that a caller can drive it without the plugin,
// inject a pass at a named stage, read costs/outcomes, and that unsupported and
// unparseable regions keep their contract.
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_driver.cpp bin/libcse.a
#include <cstdio>
#include <memory>
#include <string>

#include "config/cse_config.h"
#include "driver/optimize.h"
#include "frontend/diagnostics.h"
#include "passes/pass.h"

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
  if (!ok) failures++;
  std::printf("%-52s %s\n", what, ok ? "OK" : "FAIL");
}

class ProbePass : public cse::Pass {
 public:
  explicit ProbePass(int& runs) : _runs(runs) {}
  std::string name() const override { return "Probe"; }
  void run(cse::IRModule&) override { ++_runs; }

 private:
  int& _runs;
};

const char* kTwoFunctions = R"(
double f(double a, double b) {
  double x = a * b;
  double y = a * b;
  return x + y;
}
double g(double a, double b) {
  double x = a + b;
  double y = a + b;
  return x - y;
}
)";

}  // namespace

int main() {
  cse::CSEConfig config;

  // a. The driver parses, optimizes and emits without any plugin pass.
  {
    cse::driver::OptimizeOptions options;
    options.config = config;
    options.collectCost = true;
    options.verify = true;
    cse::driver::OptimizeResult result =
        cse::driver::optimizeRegion(kTwoFunctions, options);

    expect(result.outcome == cse::driver::RegionOutcome::Optimized,
           "a. region is optimized");
    expect(result.code.find("_cse_") != std::string::npos,
           "a. redundant products are extracted");
    expect(result.costAfter.flops < result.costBefore.flops,
           "a. cost decreases");
    expect(result.functionCosts.size() == 2,
           "a. one cost entry per function");
    expect(result.violations.empty(), "a. clean region has no violations");
  }

  // b. A stage pass factory runs once per module, and its pass runs once.
  {
    int made = 0;
    int ran = 0;
    cse::driver::OptimizeOptions options;
    options.config = config;
    options.stagePasses.push_back(
        {cse::PipelineStage::BeforeEmit, [&]() {
           ++made;
           return std::make_unique<ProbePass>(ran);
         }});
    cse::driver::OptimizeResult result =
        cse::driver::optimizeRegion(kTwoFunctions, options);
    expect(made == 2, "b. stage pass factory called per module");
    expect(ran == 2, "b. stage pass executed per module");
    expect(result.outcome == cse::driver::RegionOutcome::Optimized,
           "b. injection does not change the outcome");
  }

  // c. A region the frontend does not model is passed through, not dropped.
  {
    const std::string source = "class NotModelled { int x; };\n";
    cse::driver::OptimizeOptions options;
    options.config = config;
    cse::driver::OptimizeResult result =
        cse::driver::optimizeRegion(source, options);
    expect(result.outcome == cse::driver::RegionOutcome::SkippedUnsupported,
           "c. unmodelled region is skipped as unsupported");
    expect(result.code == source, "c. skipped region passes through unchanged");
    expect(!result.skipReason.empty(), "c. skip reason is reported");
  }

  // d. A frontend rejection propagates as a typed CSEError.
  {
    bool threw = false;
    bool typed = false;
    try {
      cse::driver::OptimizeOptions options;
      options.config = config;
      cse::driver::optimizeRegion("double f( { return 0; }", options);
    } catch (const cse::CSEError& e) {
      threw = true;
      typed = !e.diagnostic().code.empty() && !e.diagnostic().phase.empty();
    } catch (...) {
      threw = true;
    }
    expect(threw, "d. unparseable region throws");
    expect(typed, "d. the error carries a diagnostic code and phase");
  }

  // e. Output is deterministic across calls.
  {
    cse::driver::OptimizeOptions options;
    options.config = config;
    const std::string first =
        cse::driver::optimizeRegion(kTwoFunctions, options).code;
    const std::string second =
        cse::driver::optimizeRegion(kTwoFunctions, options).code;
    expect(first == second, "e. repeated runs are byte-identical");
  }

  if (failures == 0) std::printf("ALL DRIVER CHECKS PASSED\n");
  return failures == 0 ? 0 : 1;
}
