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
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include "config/cse_config.h"
#include "driver/file.h"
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

  // f. A preprocessor directive has no AST node, so regenerating the region
  // would delete the guard and revive what it protects (`#if 0` code). The
  // region is passed through verbatim and reported unsupported -- at top level
  // and inside a function body alike; the body case used to be a parse error.
  {
    const std::string topLevel =
        "#if 0\n"
        "double ghost(double x) { return -1.0; }\n"
        "#endif\n"
        "double f(double a, double b) {\n"
        "  double x = a * b;\n"
        "  double y = a * b;\n"
        "  return x + y;\n"
        "}\n";
    cse::driver::OptimizeOptions options;
    options.config = config;
    cse::driver::OptimizeResult result =
        cse::driver::optimizeRegion(topLevel, options);
    expect(result.outcome == cse::driver::RegionOutcome::SkippedUnsupported,
           "f. top-level directive region is skipped as unsupported");
    expect(result.code == topLevel,
           "f. top-level directive region passes through unchanged");
    expect(result.skipReason.find("#if 0") != std::string::npos &&
               result.skipReason.find("line 1") != std::string::npos,
           "f. skip reason names the directive and its line");

    const std::string body =
        "double g(double a) {\n"
        "#if 0\n"
        "  return -1.0;\n"
        "#endif\n"
        "  return a + a;\n"
        "}\n";
    bool threw = false;
    try {
      cse::driver::OptimizeResult inner =
          cse::driver::optimizeRegion(body, options);
      expect(inner.outcome == cse::driver::RegionOutcome::SkippedUnsupported,
             "f. directive inside a body is a skip, not a parse error");
      expect(inner.code == body, "f. body directive region passes through");
    } catch (...) {
      threw = true;
    }
    expect(!threw, "f. body directive does not throw");
  }

  // g. ParseResult keeps one vector per top-level category and no order between
  // them, so a region mixing categories cannot be regenerated in source order:
  // the namespace/using block would move ahead of what it depends on. Refuse it
  // rather than emit code whose declarations follow their uses.
  {
    auto expectMixed = [&](const std::string& source, const char* what,
                           const char* needle) {
      cse::driver::OptimizeOptions options;
      options.config = config;
      cse::driver::OptimizeResult result =
          cse::driver::optimizeRegion(source, options);
      expect(result.outcome == cse::driver::RegionOutcome::SkippedUnsupported,
             what);
      expect(result.code == source, "g. mixed region passes through unchanged");
      expect(result.skipReason.find("mixes top-level constructs") !=
                     std::string::npos &&
                 result.skipReason.find(needle) != std::string::npos,
             "g. skip reason names the categories");
    };
    expectMixed(
        "double helper(double v) { return v + 1.0; }\n"
        "namespace ns {\n"
        "double g(double a, double b) {\n"
        "  double x = a * b;\n"
        "  double y = a * b;\n"
        "  return helper(x) + y;\n"
        "}\n"
        "}\n",
        "g. function before the namespace it calls is skipped",
        "namespace");
    expectMixed(
        "struct S { double x; double y; };\n"
        "using Alias = S;\n"
        "double f(Alias p) { return p.x * p.y; }\n",
        "g. using declaration before the struct it names is skipped",
        "using declaration");
  }

  // g2. The same ordering problem exists inside a namespace body; the
  // top-level check does not see it.
  {
    const std::string source =
        "namespace ns {\n"
        "struct S { double x; };\n"
        "using Alias = S;\n"
        "double f(Alias a) { return a.x + a.x; }\n"
        "}\n";
    cse::driver::OptimizeOptions options;
    options.config = config;
    cse::driver::OptimizeResult result =
        cse::driver::optimizeRegion(source, options);
    expect(result.outcome == cse::driver::RegionOutcome::SkippedUnsupported,
           "g2. namespace-internal mixed categories are skipped");
    expect(result.code == source,
           "g2. namespace-internal mixed region passes through unchanged");
    expect(result.skipReason.find("mixes constructs inside namespace ns") !=
               std::string::npos,
           "g2. skip reason names the namespace and categories");
  }

  // h. A file without a marker is not an optimized file: exit 1, no output
  // document, and the explanation reaches the caller's stream, not std::cerr.
  {
    cse::driver::FileOptions options;
    options.inputPath = "driver_no_marker.cpp";
    std::ostringstream routed;
    options.diagnostics = &routed;
    std::ostringstream leaked;
    std::streambuf* saved = std::cerr.rdbuf(leaked.rdbuf());
    cse::driver::FileResult result = cse::driver::optimizeFile(
        "double f(double x) { return x; }\n", options);
    std::cerr.rdbuf(saved);
    expect(result.exitCode == 1, "h. a source without markers exits 1");
    expect(!result.hasOutput && result.regions == 0,
           "h. a source without markers produces no output");
    expect(routed.str().find("No //@cse markers found") != std::string::npos,
           "h. the no-marker diagnostic goes to the caller's stream");
    expect(leaked.str().empty(), "h. no diagnostic leaks to std::cerr");
  }

  // i. The file driver has no directive test of its own: it reports whatever
  // optimizeRegion decided, so the lexer stays the single authority. The region
  // is passed through, counted as skipped-unsupported, and still exits 0.
  {
    const std::string source =
        "//@cse\n"
        "double guarded(double x) {\n"
        "#if 0\n"
        "  return -1.0;\n"
        "#endif\n"
        "  return x + x;\n"
        "}\n";
    cse::driver::FileOptions options;
    options.inputPath = "driver_pp.cpp";
    std::ostringstream diag;
    options.diagnostics = &diag;
    cse::driver::FileResult result =
        cse::driver::optimizeFile(source, options);
    expect(result.exitCode == 0 && result.hasOutput,
           "i. a directive region is a legal no-op (exit 0)");
    expect(result.unsupportedRegions == 1 && result.optimizedRegions == 0,
           "i. the file driver counts the region as skipped-unsupported");
    expect(result.output.find("#if 0") != std::string::npos &&
               result.output.find("return -1.0;") != std::string::npos,
           "i. the guarded body survives in the output");
    expect(diag.str().find("CSE-REGION-UNSUPPORTED") != std::string::npos &&
               diag.str().find("preprocessor directive") != std::string::npos,
           "i. the skip reason is routed to the diagnostics stream");
  }

  // j. The expansion budget is a per-region refusal: a region whose optimized
  // IR would exceed it is passed through unchanged and reported with the stable
  // CSE-REGION-BUDGET code. A caller lowers the limits through OptimizeOptions;
  // the normal budget leaves this source optimized.
  {
    const std::string source = "double f(double a) { return (a + a) + (a + a); }";
    cse::driver::OptimizeOptions options;
    options.config = config;
    options.budget.maxEmittedRefs = 2;
    cse::driver::OptimizeResult result =
        cse::driver::optimizeRegion(source, options);
    expect(result.outcome == cse::driver::RegionOutcome::SkippedUnsupported,
           "j. an over-budget region is skipped");
    expect(result.code == source, "j. an over-budget region passes through");
    expect(result.skipReason.find("CSE-REGION-BUDGET") != std::string::npos,
           "j. the budget skip carries a stable code");
    expect(result.functionCosts.empty() && result.costAfter.flops == 0,
           "j. a skipped region reports no partial cost");
  }

  // k. The file driver counts an over-budget region in the existing
  // skipped-unsupported bucket: exit 0, source preserved, reason routed.
  {
    const std::string source =
        "//@cse\n"
        "double f(double a) { return (a + a) + (a + a); }\n";
    cse::driver::FileOptions options;
    options.inputPath = "driver_budget.cpp";
    options.optimize.config = config;
    options.optimize.budget.maxEmittedRefs = 2;
    std::ostringstream diag;
    options.diagnostics = &diag;
    cse::driver::FileResult result =
        cse::driver::optimizeFile(source, options);
    expect(result.exitCode == 0 && result.hasOutput,
           "k. an over-budget region is a legal no-op (exit 0)");
    expect(result.unsupportedRegions == 1 && result.optimizedRegions == 0,
           "k. the file driver counts it as skipped-unsupported");
    expect(result.output == source,
           "k. an over-budget region is passed through unchanged");
    expect(diag.str().find("CSE-REGION-BUDGET") != std::string::npos,
           "k. the budget reason reaches the diagnostics stream");
  }

  if (failures == 0) std::printf("ALL DRIVER CHECKS PASSED\n");
  return failures == 0 ? 0 : 1;
}
