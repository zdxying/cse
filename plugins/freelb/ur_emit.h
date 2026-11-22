#pragma once
#include <string>
#include <vector>

#include "analysis/cost_model.h"

namespace cse {
namespace freelb {

// FreeLB `.ur.h` specialization generator.
//
// Reads a production header marked with `// @cse` (e.g. src/lbm/equilibrium.h),
// instantiates every marked template struct for each supported lattice set,
// optimizes the method bodies with the generic CSE pipeline and writes a
// `*.ur.h` fragment containing the partial specializations for each lattice set.
//
// The CLI mirrors the previous tool:
//   csegen <input.h> <output.h>
//   csegen --cost [--json] [--lattice NAME]... <input.h> <output.h>

struct UrConfig {
  std::string include;  // include path emitted in the generated header
  std::string ns;       // namespace wrapping the specializations
};

// One measured method specialization. Before/after are taken from the exact
// pipeline that emits the code, so the cost always matches the generated
// `.ur.h` (including vector lowering / counter-prop / recombine choices).
struct UrCostEntry {
  std::string lattice;   // e.g. "D3Q19"
  std::string function;  // e.g. "UImpl::apply"
  int component = -1;    // TLatSetD component index, or -1
  CostResult before;
  CostResult after;
};

struct UrCostReport {
  std::vector<UrCostEntry> entries;
};

struct UrGenerateOptions {
  // When non-null, measure before/after cost for every emitted method.
  UrCostReport* report = nullptr;
  // When non-empty, only these lattice set names are generated/costed
  // (e.g. {"D3Q19"}); empty means all supported sets. A name this generator
  // does not know is an error: the old filter matched nothing and produced a
  // header with zero specializations while reporting success.
  std::vector<std::string> lattices;
};

// What a run actually wrote. The summary lines used to derive the specialization
// count as `structs x lattice sets`, which is wrong for the per-component
// specializations (`ScalarForcePopImpl`: d per lattice set) and stayed non-zero
// when the lattice filter had matched nothing. Callers and the csegen smoke test
// check these fields against the emitted text instead of trusting the summary.
struct UrCoverage {
  int regions = 0;          // marked regions found
  int structs = 0;          // structs that produced at least one specialization
  int skippedStructs = 0;   // structs whose template parameter list is unknown
  int functionsInRegions = 0;  // free functions ignored (only structs emit)
  int specializations = 0;  // specialization definitions written to the output
};

// Detect the include/namespace from the input file basename (moment.h,
// equilibrium.h, force.h). Throws std::runtime_error for unknown inputs.
UrConfig detectUrConfig(const std::string& inputPath);

// Generate `outputPath` from `inputPath`. Returns false on failure and leaves
// `outputPath` untouched: an unknown lattice name, a marked region this
// generator cannot regenerate (a namespace or an unmodeled top-level
// construct), and a run that would emit no specialization at all are all
// errors, not a successful empty file. When `coverage` is non-null it receives
// the counts of what was written; it is only filled on success.
bool generateUrHeader(const std::string& inputPath,
                      const std::string& outputPath,
                      const UrGenerateOptions& opts = {},
                      UrCoverage* coverage = nullptr);

}  // namespace freelb
}  // namespace cse
