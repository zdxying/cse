#include "file.h"

#include <exception>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "../frontend/diagnostics.h"
#include "../frontend/lexer.h"
#include "../frontend/region_extractor.h"

namespace cse::driver {
namespace {

std::ostream& diagnostics(const FileOptions& options) {
  return options.diagnostics ? *options.diagnostics : std::cerr;
}

// Collect the declared-type facts a region cannot see for itself: aliases
// (`using RealRef = double&;`, `typedef double* RealPtr;`) and the names of
// struct/class/enum types declared anywhere in the file. They turn a spelling
// like `RealRef` from an unresolvable identifier into a Reference, and keep a
// by-value `Pair p` a private local instead of an unknown aliasable root.
//
// Token-based, so comments and string literals cannot fool it. The scan is
// deliberately shallow: a declaration it does not model simply contributes no
// fact, and the consumers fall back to AliasClass::Unknown (conservative).
void scanTypeFacts(const std::string& source, CSEConfig& config) {
  Lexer lexer(source, config);
  const std::vector<Token> tokens = lexer.tokenize(/*keepComments=*/false,
                                                   /*tolerant=*/true);
  const size_t n = tokens.size();

  // A name can mean different things in different namespaces. The scan is
  // flat, so a conflicting definition makes the spelling unresolved (Unknown)
  // instead of letting one namespace's alias decide another's storage class.
  std::unordered_set<std::string> ambiguous;
  auto recordValueType = [&config, &ambiguous](const std::string& name) {
    if (name.empty() || ambiguous.count(name)) return;
    if (config.typeAliases.erase(name) > 0) {
      ambiguous.insert(name);
      return;
    }
    config.valueTypeNames.insert(name);
  };
  auto recordAlias = [&config, &ambiguous](const std::string& name,
                                           const std::string& type) {
    if (name.empty() || type.empty() || ambiguous.count(name)) return;
    auto it = config.typeAliases.find(name);
    if (it != config.typeAliases.end()) {
      if (it->second != type) {
        config.typeAliases.erase(it);
        ambiguous.insert(name);
      }
      return;
    }
    if (config.valueTypeNames.erase(name) > 0) {
      ambiguous.insert(name);
      return;
    }
    config.typeAliases[name] = type;
  };
  auto spelling = [&tokens](size_t first, size_t last, size_t skip) {
    std::string s;
    for (size_t k = first; k < last && k < tokens.size(); ++k) {
      if (k == skip) continue;
      if (!s.empty()) s += " ";
      s += tokens[k].text;
    }
    return s;
  };

  // Only declarations at namespace/global scope are facts. A function-local
  // `using`, a class member or a template parameter does not describe another
  // scope; a conditional group may not be compiled at all.
  int braceDepth = 0;
  int conditionalDepth = 0;
  for (size_t i = 0; i < n; ++i) {
    const Token& t = tokens[i];
    if (t.type == TokenType::LBrace) {
      ++braceDepth;
      continue;
    }
    if (t.type == TokenType::RBrace) {
      if (braceDepth > 0) --braceDepth;
      continue;
    }
    if (t.type == TokenType::PreprocessorDirective) {
      if (t.text.rfind("#if", 0) == 0)
        ++conditionalDepth;
      else if (t.text.rfind("#endif", 0) == 0 && conditionalDepth > 0)
        --conditionalDepth;
      continue;
    }
    if (braceDepth != 0 || conditionalDepth != 0) continue;
    // `template <class Q>` introduces a type parameter, not a type name.
    if (t.type == TokenType::Template) {
      int angle = 0;
      size_t j = i + 1;
      for (; j < n; ++j) {
        if (tokens[j].type == TokenType::Less)
          ++angle;
        else if (tokens[j].type == TokenType::Greater && angle > 0)
          --angle;
        else if (tokens[j].type == TokenType::Semicolon && angle == 0)
          break;
        else if (angle == 0 && tokens[j].type == TokenType::LBrace)
          break;
      }
      i = j - 1;
      continue;
    }
    if (t.type == TokenType::Struct || t.type == TokenType::Class) {
      if (i + 1 < n && tokens[i + 1].type == TokenType::Identifier)
        recordValueType(tokens[i + 1].text);
      continue;
    }
    if (t.type == TokenType::Identifier && t.text == "enum") {
      size_t j = i + 1;
      if (j < n && tokens[j].type == TokenType::Class) ++j;  // enum class
      if (j < n && tokens[j].type == TokenType::Identifier)
        recordValueType(tokens[j].text);
      continue;
    }
    if (t.type == TokenType::Using && i + 2 < n &&
        tokens[i + 1].type == TokenType::Identifier &&
        tokens[i + 2].type == TokenType::Assign) {
      const std::string alias = tokens[i + 1].text;
      size_t j = i + 3;
      int angle = 0;
      while (j < n && !(tokens[j].type == TokenType::Semicolon && angle == 0)) {
        if (tokens[j].type == TokenType::Less) ++angle;
        if (tokens[j].type == TokenType::Greater && angle > 0) --angle;
        ++j;
      }
      const std::string type = spelling(i + 3, j, n);
      if (type.find('{') != std::string::npos)
        recordValueType(alias);  // `using X = struct { ... };`
      else
        recordAlias(alias, type);
      i = j;
      continue;
    }
    if (t.type == TokenType::Identifier && t.text == "typedef") {
      size_t j = i + 1;
      size_t lastIdent = n;
      std::string lastText;
      while (j < n && tokens[j].type != TokenType::Semicolon) {
        if (tokens[j].type == TokenType::Identifier) {
          lastIdent = j;
          lastText = tokens[j].text;
        }
        ++j;
      }
      if (lastIdent < n) {
        // Keep the declarator suffix (`[8]`, `(*)(double)`) as part of the
        // underlying spelling; otherwise an array/function typedef looks like
        // a private scalar and its loads are shared across writes.
        const std::string underlying = spelling(i + 1, j, lastIdent);
        if (underlying.find('{') != std::string::npos)
          recordValueType(lastText);
        else
          recordAlias(lastText, underlying);
      }
      i = j;
      continue;
    }
  }
}

}  // namespace

FileResult optimizeFile(const std::string& source, const FileOptions& options) {
  FileResult result;

  // Region code carries no declarations from outside its marker, so the
  // frontend facts that decide a parameter's alias class are gathered here.
  FileOptions opts = options;
  scanTypeFacts(source, opts.optimize.config);
  // Marker recognition lives entirely in the extractor: it is the one place
  // that knows what a marker line is. The driver does not normalize `// @cse`
  // by scanning for the first `//` on a line -- that truncated trailing text
  // and corrupted string literals containing the marker spelling.
  auto regions = RegionExtractor().extract(source);
  result.regions = regions.size();
  if (regions.empty()) {
    diagnostics(options) << "No //@cse markers found in " << opts.inputPath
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

    // A region the frontend cannot read is reported and passed through
    // unchanged while the rest of the file is still optimized. Directive
    // handling lives in optimizeRegion (it decides from the lexer token stream,
    // like RegionExtractor does), so this driver has one authority for it: the
    // outcome below.
    try {
      auto opt = optimizeRegion(region.code, opts.optimize);
      result.output += opt.code;

      // Every region lands in exactly one bucket, and a non-optimized region is
      // named here -- "the optimizer silently did nothing" cannot masquerade as
      // an optimized file.
      switch (opt.outcome) {
        case RegionOutcome::Optimized:
          result.optimizedRegions++;
          break;
        case RegionOutcome::SkippedUnsupported:
          err << opts.inputPath << ":" << region.startLine
              << ": region skipped [CSE-REGION-UNSUPPORTED]: "
              << opt.skipReason << "\n";
          result.unsupportedRegions++;
          break;
        case RegionOutcome::SkippedUnparseable:
          // Not returned: an unparseable region throws a CSEError, handled
          // below. Listed so the switch stays exhaustive over the contract.
          err << opts.inputPath << ":" << region.startLine
              << ": region skipped [CSE-REGION-UNPARSEABLE]\n";
          result.unparseableRegions++;
          break;
        case RegionOutcome::AbortInternal:
          err << opts.inputPath << ":" << region.startLine
              << ": region aborted [CSE-INTERNAL]\n";
          result.internalRegions++;
          break;
      }

      result.violations.insert(result.violations.end(), opt.violations.begin(),
                               opt.violations.end());

      if (opts.optimize.collectCost) {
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
      err << opts.inputPath << ":" << (region.startLine + d.line) << ":"
          << d.col << ": ";
      if (!d.code.empty()) err << "[" << d.code << "] ";
      // A value-position assignment is a legal C++ construct the IR does not
      // model, not a source error. Count it with the unsupported regions so
      // the documented "legal no-op -> exit 0" contract holds; other build
      // failures stay unreadable.
      if (d.code == "CSE-BUILD-ASSIGN-EXPR") {
        err << "region skipped [CSE-REGION-UNSUPPORTED]: " << d.message
            << " -- region passed through unchanged\n";
        result.unsupportedRegions++;
      } else {
        err << d.phase << " error: " << d.message
            << " -- region passed through unchanged\n";
        result.unparseableRegions++;
      }
      result.output += region.code;
    } catch (const std::exception& e) {
      // A failure that is not a frontend rejection is a bug in this tool, not a
      // property of the input. Report it as such; the exit code makes it
      // distinguishable from a merely unreadable region.
      err << opts.inputPath << ":" << region.startLine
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
