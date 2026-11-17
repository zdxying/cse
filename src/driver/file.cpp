#include "file.h"

#include <exception>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "../frontend/diagnostics.h"
#include "../frontend/region_extractor.h"

namespace cse::driver {
namespace {

std::ostream& diagnostics(const FileOptions& options) {
  return options.diagnostics ? *options.diagnostics : std::cerr;
}

}  // namespace

FileResult optimizeFile(const std::string& source, const FileOptions& options) {
  FileResult result;

  // Marker recognition lives entirely in the extractor: it is the one place
  // that knows what a marker line is. The driver does not normalize `// @cse`
  // by scanning for the first `//` on a line -- that truncated trailing text
  // and corrupted string literals containing the marker spelling.
  auto regions = RegionExtractor().extract(source);
  result.regions = regions.size();
  if (regions.empty()) {
    diagnostics(options) << "No //@cse markers found in " << options.inputPath
                         << "\n";
    return result;
  }

  std::vector<std::string> allLines;
  std::istringstream iss(source);
  std::string line;
  while (std::getline(iss, line)) allLines.push_back(line);

  std::ostream& err = diagnostics(options);
  size_t lastEnd = 0;
  for (const auto& region : regions) {
    // Copy lines before this region
    for (size_t i = lastEnd; i < region.startLine - 1 && i < allLines.size();
         i++) {
      result.output += allLines[i] + "\n";
    }

    // Copy the //@cse marker line
    if (region.startLine - 1 < allLines.size()) {
      result.output += allLines[region.startLine - 1] + "\n";
    }

    // A preprocessor directive inside the region is invisible to the frontend:
    // the lexer drops the whole line, so the guard never reaches the parser and
    // the code it protects is compiled as if it were live. Regenerating from the
    // AST then deletes the directive *and* resurrects whatever it guarded --
    // `#if 0` code silently becomes the function body. There is nothing to
    // regenerate a directive from, so the region is passed through verbatim.
    if (region.hasDirectives) {
      result.output += region.code;
      err << options.inputPath << ":" << region.startLine
          << ": region skipped [CSE-REGION-UNSUPPORTED]: preprocessor "
             "directive in region (not modelled by the frontend)\n";
      result.unsupportedRegions++;
      lastEnd = region.endLine;
      continue;
    }

    // A region the frontend cannot read is reported and passed through
    // unchanged while the rest of the file is still optimized.
    try {
      auto opt = optimizeRegion(region.code, options.optimize);
      result.output += opt.code;

      // Every region lands in exactly one bucket, and a non-optimized region is
      // named here -- "the optimizer silently did nothing" cannot masquerade as
      // an optimized file.
      switch (opt.outcome) {
        case RegionOutcome::Optimized:
          result.optimizedRegions++;
          break;
        case RegionOutcome::SkippedUnsupported:
          err << options.inputPath << ":" << region.startLine
              << ": region skipped [CSE-REGION-UNSUPPORTED]: "
              << opt.skipReason << "\n";
          result.unsupportedRegions++;
          break;
        case RegionOutcome::SkippedUnparseable:
          // Not returned: an unparseable region throws a CSEError, handled
          // below. Listed so the switch stays exhaustive over the contract.
          err << options.inputPath << ":" << region.startLine
              << ": region skipped [CSE-REGION-UNPARSEABLE]\n";
          result.unparseableRegions++;
          break;
        case RegionOutcome::AbortInternal:
          err << options.inputPath << ":" << region.startLine
              << ": region aborted [CSE-INTERNAL]\n";
          result.internalRegions++;
          break;
      }

      result.violations.insert(result.violations.end(), opt.violations.begin(),
                               opt.violations.end());

      if (options.optimize.collectCost) {
        result.totalBefore += opt.costBefore;
        result.totalAfter += opt.costAfter;
        result.functionCosts.insert(result.functionCosts.end(),
                                    opt.functionCosts.begin(),
                                    opt.functionCosts.end());
      }
    } catch (const CSEError& e) {
      // The diagnostic's line is relative to the region text; report the line
      // in the file the user handed us (the region body starts one line after
      // its //@cse marker, which is region.startLine).
      const Diagnostic& d = e.diagnostic();
      err << options.inputPath << ":" << (region.startLine + d.line) << ":"
          << d.col << ": ";
      if (!d.code.empty()) err << "[" << d.code << "] ";
      err << d.phase << " error: " << d.message
          << " -- region passed through unchanged\n";
      result.output += region.code;
      result.unparseableRegions++;
    } catch (const std::exception& e) {
      // A failure that is not a frontend rejection is a bug in this tool, not a
      // property of the input. Report it as such; the exit code makes it
      // distinguishable from a merely unreadable region.
      err << options.inputPath << ":" << region.startLine
          << ": region aborted [CSE-INTERNAL]: " << e.what() << "\n";
      result.output += region.code;
      result.internalRegions++;
    }

    lastEnd = region.endLine;
  }

  // Copy remaining lines
  for (size_t i = lastEnd; i < allLines.size(); i++) {
    result.output += allLines[i] + "\n";
  }

  result.hasOutput = true;

  // Exit-code contract:
  //   0  every marked region was readable (an unsupported region is a legal
  //      no-op -- a declaration-only region is reported but does not change the
  //      code, so existing callers are unaffected)
  //   2  some region was unreadable and passed through
  //   3  every region was unreadable
  //   4  an internal invariant was broken (a non-frontend failure, or a --verify
  //      violation)
  // 4 dominates: a bug in this tool must never look like a clean run.
  if (result.internalRegions > 0 || !result.violations.empty()) {
    result.exitCode = 4;
  } else if (result.unparseableRegions == 0) {
    result.exitCode = 0;
  } else {
    result.exitCode =
        result.unparseableRegions == result.regions ? 3 : 2;
  }
  return result;
}

}  // namespace cse::driver
