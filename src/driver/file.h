#pragma once
#include <cstddef>
#include <iosfwd>
#include <string>
#include <vector>

#include "optimize.h"

namespace cse::driver {

// File-level driver input: the region options plus the input name used in
// diagnostics and the stream they go to. A null stream means std::cerr.
struct FileOptions {
  OptimizeOptions optimize;
  std::string inputPath;
  std::ostream* diagnostics = nullptr;
};

struct FileResult {
  // The assembled output. Only meaningful when hasOutput is true; a source with
  // no markers produces no output file (exit code 1).
  std::string output;
  bool hasOutput = false;
  // 0 all regions readable, 1 no markers / I/O-level rejection handled by the
  // caller, 2 some region unreadable, 3 none readable, 4 internal invariant or
  // --verify violation. 4 dominates.
  int exitCode = 1;
  size_t regions = 0;
  size_t optimizedRegions = 0;
  size_t unparseableRegions = 0;
  size_t unsupportedRegions = 0;
  size_t internalRegions = 0;
  CostResult totalBefore;
  CostResult totalAfter;
  std::vector<FunctionCost> functionCosts;
  std::vector<std::string> violations;
};

// Split `source` at its //@cse markers, optimize each region, and copy
// everything else through unchanged. Diagnostics (skip reasons, parse errors)
// are written to options.diagnostics; the coverage summary and cost report stay
// with the caller, which owns the CLI presentation.
FileResult optimizeFile(const std::string& source, const FileOptions& options);

}  // namespace cse::driver
