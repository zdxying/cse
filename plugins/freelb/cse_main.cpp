#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include "analysis/cost_model.h"
#include "config.h"
#include "driver/file.h"
#include "driver/optimize.h"
#include "lattice_resolve.h"
#include "passes/pipeline.h"

using cse::driver::FunctionCost;
using cse::driver::OptimizeResult;
using cse::driver::RegionOutcome;

static void printUsage(const char* prog) {
  std::cerr << "Usage: " << prog << " <input.cpp> [options]\n"
            << "Options:\n"
            << "  -r, --recombine    Enable expression recombination\n"
            << "  -c, --cost         Analyze and report FLOP cost comparison\n"
            << "  -s, --safe         FreeLB profile: conservative semantics (no unsafe rules)\n"
            << "  --generic          Generic C++ profile: plain CSEConfig, no FreeLB hooks\n"
            << "  -v, --verbose      Print each pass as it runs (to stderr)\n"
            << "  --dump-ir          Print the IR before and after each pass (to stdout)\n"
            << "  --verify           Check pass invariants (effect preservation); exit 4 on violation\n"
            << "  --json             Output in JSON format (use with -c)\n"
            << "  --lattice NAME     FreeLB profile only: lattice set for LatSet::* resolution\n"
            << "                     and the cost model (D2Q5, D2Q9, D3Q7, D3Q15, D3Q19, D3Q27)\n"
            << "  -h, --help         Show this help\n"
            << "\n"
            << "Exit status: 1 if no markers were found or an input/output file\n"
            << "             could not be opened (no output is written), 0 if every\n"
            << "             marked region was readable (an unsupported region is a\n"
            << "             legal no-op), 2 if some regions were unreadable and passed\n"
            << "             through, 3 if none were readable, 4 if an internal\n"
            << "             invariant was broken or --verify failed.\n";
}

int main(int argc, char* argv[]) {
  if (argc < 2) {
    printUsage(argv[0]);
    return 1;
  }

  std::string inputFile;
  std::string latticeName;
  bool enableRecombine = false;
  bool collectCost = false;
  bool outputJson = false;
  bool safeMode = false;
  bool genericMode = false;
  bool verbose = false;
  bool dumpIR = false;
  bool verify = false;

  for (int i = 1; i < argc; i++) {
    std::string arg = argv[i];
    if (arg == "-h" || arg == "--help") {
      printUsage(argv[0]);
      return 0;
    } else if (arg == "-r" || arg == "--recombine") {
      enableRecombine = true;
    } else if (arg == "-c" || arg == "--cost") {
      collectCost = true;
    } else if (arg == "-s" || arg == "--safe") {
      safeMode = true;
    } else if (arg == "--generic") {
      genericMode = true;
    } else if (arg == "-v" || arg == "--verbose") {
      verbose = true;
    } else if (arg == "--dump-ir") {
      dumpIR = true;
    } else if (arg == "--verify") {
      verify = true;
    } else if (arg == "--json") {
      outputJson = true;
    } else if (arg == "--lattice") {
      if (i + 1 >= argc) {
        std::cerr << "Error: --lattice requires a name\n";
        printUsage(argv[0]);
        return 1;
      }
      latticeName = argv[++i];
    } else if (arg[0] != '-') {
      inputFile = arg;
    } else {
      std::cerr << "Unknown option: " << arg << "\n";
      printUsage(argv[0]);
      return 1;
    }
  }

  if (genericMode && !latticeName.empty()) {
    std::cerr << "Error: --lattice requires the FreeLB profile (omit --generic)\n";
    return 1;
  }

  // The default profile is FreeLB-flavored (aggressive algebraic rules, its
  // token filter and vector hooks). --generic starts from plain CSEConfig, so
  // arbitrary C++ gets no project semantics; -s is the FreeLB profile's
  // conservative mode and is redundant (a no-op) under --generic.
  cse::freelb::LatticeConfig latCfg;
  cse::CSEConfig config;
  if (genericMode) {
    config = cse::CSEConfig{};
  } else {
    latCfg = cse::freelb::createLatticeConfig(latticeName);
    config = cse::freelb::createFreeLBConfig(latCfg);
  }
  if (safeMode && !genericMode) {
    cse::freelb::LatticeConfig safeLat = latCfg;
    cse::CSEConfig safe = cse::freelb::createFreeLBConfig(safeLat);
    safe.tokenFilter = config.tokenFilter;  // keep parsing behavior
    safe.simplifyBraceInit = false;
    safe.assumeNumericCommutative = false;
    safe.assumeNumericAssociative = false;
    safe.allowFpReassoc = false;
    // The signed-zero / special-value identities are licensed by their own
    // switch, so `-s` has to clear it too. It used to be left on, which was
    // inert only because AlgebraicSimplify gates every identity on `numeric_`
    // (comm && assoc, off under `-s`). CleanupPass's chained-additive merge is
    // gated on this switch directly and has no `numeric_` gate, so leaving it on
    // let `-s` drop a leading zero and turn +inf into -inf.
    safe.allowUnsafeFpIdentities = false;
    safe.noAlias = false;
    // The zero identities substitute a constant whose kind cannot be proven
    // from the operands; under `-s` that is not a licence to assume floating.
    safe.assumeFloatOperands = false;
    safe.isPureFunction = nullptr;
    config = safe;
  }

  // `-r` is an explicit request for expression recombination, which is itself a
  // floating-point regrouping (`a*x + a*y -> a*(x+y)` rounds differently), so the
  // request carries its own allowFpReassoc licence. Without this, `-s -r` would
  // silently disable the very pass the user asked for, because `-s` clears
  // allowFpReassoc. Only ExprRecombine is affected: the other allowFpReassoc
  // consumers also require `assoc`/`numeric_`, which `-s` keeps off.
  if (enableRecombine) {
    config.allowFpReassoc = true;
  }

  cse::driver::OptimizeOptions options;
  options.config = config;
  options.enableRecombine = enableRecombine;
  options.collectCost = collectCost;
  options.verbose = verbose;
  options.dumpIR = dumpIR;
  options.verify = verify;
  if (!genericMode) {
    options.stagePasses.push_back(
        {cse::PipelineStage::AfterUnroll,
         [latCfg]() -> std::unique_ptr<cse::Pass> {
           return cse::freelb::createLatticeResolvePass(latCfg.alias,
                                                        latCfg.name);
         }});
  }

  if (inputFile.empty()) {
    std::cerr << "Error: no input file specified\n";
    printUsage(argv[0]);
    return 1;
  }

  // Read input file
  std::ifstream ifs(inputFile);
  if (!ifs.is_open()) {
    std::cerr << "Error: cannot open file " << inputFile << "\n";
    return 1;
  }
  std::string source(
    (std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  ifs.close();

  // Marker recognition, region assembly and the exit-code contract live in the
  // core file driver. The CLI owns only the file name and the presentation.
  cse::driver::FileOptions fileOptions;
  fileOptions.optimize = options;
  fileOptions.inputPath = inputFile;
  auto file = cse::driver::optimizeFile(source, fileOptions);
  if (!file.hasOutput) return file.exitCode;

  // Write output file
  std::string outputFile = inputFile + ".cse";
  std::ofstream ofs(outputFile);
  if (!ofs.is_open()) {
    std::cerr << "Error: cannot write to " << outputFile << "\n";
    return 1;
  }
  ofs << file.output;
  ofs.close();

  std::cout << "Optimized output written to " << outputFile << "\n";

  // Coverage summary: every marked region must land in exactly one bucket. A
  // skipped region is visible here and (for the unsupported case) named above,
  // instead of vanishing into an exit-0 "success".
  std::cerr << "cse: coverage: " << file.regions << " regions ("
            << file.optimizedRegions << " optimized, " << file.unparseableRegions
            << " skipped-unreadable, " << file.unsupportedRegions
            << " skipped-unsupported, " << file.internalRegions
            << " aborted-internal)\n";

  // Cost analysis output
  if (collectCost) {
    long long saved = file.totalBefore.savedFlops(file.totalAfter);
    double pct = file.totalBefore.savedPercent(file.totalAfter);

    auto jsonSide = [](const char* tag, const cse::CostResult& r) {
      std::cout << "  \"" << tag << "\": {\"flops\":" << r.flops
                << ",\"vectorOps\":" << r.vectorOps
                << ",\"memOps\":" << r.memOps
                << ",\"nodes\":" << r.totalNodes
                << ",\"stmts\":" << r.stmts << ",\"vars\":" << r.vars
                << ",\"unknownLoops\":" << r.unknownLoops
                << ",\"unmodeledCalls\":" << r.unmodeledCalls << "},\n";
    };

    if (outputJson) {
      std::cout << "{\n";
      jsonSide("before", file.totalBefore);
      jsonSide("after", file.totalAfter);
      std::cout << "  \"saved\": {\"flops\":" << saved
                << ",\"percent\":" << std::round(pct * 10.0) / 10.0 << "},\n";
      std::cout << "  \"skipped\": "
                << (file.unparseableRegions + file.unsupportedRegions +
                    file.internalRegions)
                << "\n";
      std::cout << "}\n";
    } else {
      std::cout << "\n=== FLOP Cost Analysis ===\n";

      if (!file.functionCosts.empty()) {
        std::cout << "\nPer-function breakdown:\n";
        std::cout << "  " << std::left << std::setw(35) << "Function"
                  << std::right << std::setw(10) << "Before"
                  << std::setw(10) << "After"
                  << std::setw(10) << "Saved"
                  << std::setw(8) << "%" << "\n";
        std::cout << "  " << std::string(73, '-') << "\n";

        for (const auto& fc : file.functionCosts) {
          long long fsaved = fc.before.savedFlops(fc.after);
          double fpct = fc.before.savedPercent(fc.after);
          std::cout << "  " << std::left << std::setw(35) << fc.name
                    << std::right << std::setw(10) << fc.before.flops
                    << std::setw(10) << fc.after.flops
                    << std::setw(10) << fsaved
                    << std::setw(7) << std::fixed << std::setprecision(1)
                    << fpct << "%\n";
        }
        std::cout << "  " << std::string(73, '-') << "\n";
      }

      auto printCost = [](const char* label, const cse::CostResult& b,
                          const cse::CostResult& a) {
        std::cout << label << ":\n"
                  << "  Before:  " << b.flops << " flops, "
                  << b.vectorOps << " vector-ops, " << b.memOps << " mem-ops, "
                  << b.totalNodes << " nodes, " << b.stmts << " stmts, "
                  << b.vars << " vars\n"
                  << "  After:   " << a.flops << " flops, "
                  << a.vectorOps << " vector-ops, " << a.memOps << " mem-ops, "
                  << a.totalNodes << " nodes, " << a.stmts << " stmts, "
                  << a.vars << " vars\n";
        long long s = b.savedFlops(a);
        double p = b.savedPercent(a);
        std::cout << "  Saved:   " << s << " flops ("
                  << std::round(p * 10.0) / 10.0 << "%)\n";
      };
      printCost("Total", file.totalBefore, file.totalAfter);

      long long covLoops = file.totalBefore.unknownLoops + file.totalAfter.unknownLoops;
      long long covCalls =
          file.totalBefore.unmodeledCalls + file.totalAfter.unmodeledCalls;
      if (covLoops || covCalls) {
        std::cout << "  Coverage: " << covLoops << " unresolved loops, "
                  << covCalls << " unmodeled calls (flops is a lower bound)\n";
      }
    }
  }

  if (!file.violations.empty()) {
    std::cerr << "cse: --verify found " << file.violations.size()
              << " invariant violation(s):\n";
    for (const auto& v : file.violations) std::cerr << v;
  }
  return file.exitCode;
}
