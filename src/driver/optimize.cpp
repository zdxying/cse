#include "optimize.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../backend/codegen.h"
#include "../frontend/ast_emit.h"
#include "../frontend/lexer.h"
#include "../frontend/parser.h"
#include "../frontend/token.h"
#include "../ir/ir_module.h"
#include "../lower/ir_builder.h"

namespace cse::driver {
namespace {

// Name the top-level categories a region mixes, or return "" when it holds at
// most one. ParseResult keeps one vector per category, each in source order, but
// records nothing that relates a function to a struct, a `using` declaration or
// a namespace. Regeneration emits the categories as blocks (using, namespaces,
// structs, functions), so a mixed region comes back in a different order: a
// namespace can precede the function it calls, and a `using` alias can precede
// the struct it names. Only a single-category region round-trips in its original
// order, so the caller refuses anything else instead of emitting wrong order.
std::string mixedTopLevelCategories(const Parser::ParseResult& parsed) {
  std::vector<std::string> present;
  if (!parsed.functions.empty()) present.push_back("function");
  if (!parsed.structDefs.empty()) present.push_back("struct");
  if (!parsed.usingDecls.empty()) present.push_back("using declaration");
  if (!parsed.namespaces.empty()) present.push_back("namespace");
  // Functions and structs are both emitted struct-first; that order is valid
  // for any source that compiled (a struct cannot call a function declared
  // later, and a function using a later struct was already invalid). A using
  // declaration or a namespace can name a type/function across the boundary,
  // so either one mixed with anything else is refused.
  if (present.size() < 2) return {};
  if (parsed.usingDecls.empty() && parsed.namespaces.empty()) return {};
  std::string list;
  for (size_t i = 0; i < present.size(); ++i) {
    if (i > 0) list += (i + 1 == present.size()) ? " and " : ", ";
    list += present[i];
  }
  return list;
}

// The namespace body is emitted by the same category-grouped path, so it has
// the same ordering problem; check it before recursing.
std::string mixedNamespaceCategories(const NamespaceDef& ns) {
  std::vector<std::string> present;
  if (!ns.functions.empty()) present.push_back("function");
  if (!ns.structDefs.empty()) present.push_back("struct");
  if (!ns.usingDecls.empty()) present.push_back("using declaration");
  if (present.size() < 2) return {};
  // Function+struct is emitted struct-first and is valid for compiled input;
  // a using declaration is the only cross-category name that this grouping
  // cannot place safely.
  if (ns.usingDecls.empty()) return {};
  std::string list;
  for (size_t i = 0; i < present.size(); ++i) {
    if (i > 0) list += (i + 1 == present.size()) ? " and " : ", ";
    list += present[i];
  }
  return "namespace " + ns.name + " (" + list + ")";
}

// Set when any function of a region exceeds its expansion budget. The region is
// then passed through unchanged; partial output from earlier functions is
// discarded by optimizeRegion.
struct BudgetStatus {
  bool exceeded = false;
  std::string reason;
};

// Build, run and cost one module. Both source functions and struct methods go
// through here, so the pipeline shape, the effect check and the before/after
// accounting cannot drift between them.
void runPipeline(IRModule& module, const std::string& name,
                 const OptimizeOptions& options, OptimizeResult& result,
                 BudgetStatus& budget) {
  if (options.collectCost) {
    const CostResult before = analyzeCost(module, &options.config);
    result.costBefore += before;
    result.functionCosts.push_back({name, before, {}});
  }

  PipelineBuilder pipeline(options.config, options.enableRecombine);
  for (const auto& stagePass : options.stagePasses) {
    pipeline.insert(stagePass.stage, stagePass.make());
  }
  auto pm = pipeline.build();
  pm.setCheckEffects(options.verify);
  pm.setBudget(options.budget);
  pm.runAll(module, options.verbose, options.dumpIR);
  if (pm.budgetExceeded()) {
    budget.exceeded = true;
    budget.reason = pm.budgetDetail();
    return;
  }
  for (const auto& violation : pm.effectViolations()) {
    result.violations.push_back(name + ": " + violation);
  }

  if (options.collectCost) {
    const CostResult after = analyzeCost(module, &options.config);
    result.costAfter += after;
    result.functionCosts.back().after = after;
  }
}

void optimizeFunctionsAndStructs(
    const std::vector<std::unique_ptr<FunctionDef>>& funcs,
    const std::vector<std::unique_ptr<StructDef>>& structs,
    const OptimizeOptions& options, OptimizeResult& result,
    BudgetStatus& budget) {
  // Optimize struct methods (each method gets its own IR pipeline). Pure data
  // structs (no methods) are emitted once via `dataStructs` below.
  std::vector<OptimizedStruct> optStructs;
  for (auto& sd : structs) {
    if (budget.exceeded) return;
    if (sd->methods.empty()) continue;
    OptimizedStruct os;
    os.def = toStructEmitInfo(*sd);
    for (auto& method : sd->methods) {
      auto methodMod = std::make_unique<IRModule>();
      IRBuilder builder(methodMod.get(), options.config);
      builder.buildFunction(*method);
      runPipeline(*methodMod, sd->name + "::" + method->name, options, result,
                  budget);
      if (budget.exceeded) return;
      os.methodModules.push_back(std::move(methodMod));
    }
    optStructs.push_back(std::move(os));
  }

  // Collect emit descriptions for pure data structs
  std::vector<StructEmitInfo> dataStructs;
  for (auto& sd : structs) {
    if (sd->methods.empty()) {
      dataStructs.push_back(toStructEmitInfo(*sd));
    }
  }

  // Build IR for each function: AST → DAG-based IR
  bool emitStructs = true;
  for (auto& func : funcs) {
    if (budget.exceeded) return;
    IRModule module;
    IRBuilder builder(&module, options.config);
    builder.buildFunction(*func);
    runPipeline(module, func->name, options, result, budget);
    if (budget.exceeded) return;

    // Generate code (emit struct defs only before first function)
    CodeGen codegen;
    if (emitStructs) {
      result.code += codegen.generate(
          module, dataStructs, optStructs,
          toEmitTemplateParams(func->templateParams));
      emitStructs = false;
    } else {
      result.code +=
          codegen.generate(module, {}, {},
                           toEmitTemplateParams(func->templateParams));
    }
  }

  // If no functions, emit the structs on their own. This has to include the
  // pure data structs (`dataStructs`): they are otherwise only emitted on the
  // first function iteration above, so a region that marks a data struct and
  // nothing else used to be dropped from the output entirely -- leaving the
  // file referencing a type that no longer exists.
  if (!budget.exceeded && funcs.empty() &&
      (!dataStructs.empty() || !optStructs.empty())) {
    IRModule emptyModule;
    CodeGen codegen;
    result.code += codegen.generate(emptyModule, dataStructs, optStructs);
  }
}

}  // namespace

OptimizeResult optimizeRegion(const std::string& code,
                              const OptimizeOptions& options) {
  OptimizeResult result;

  // 1. Lex: tokenize source
  Lexer lexer(code, options.config);
  auto tokens = lexer.tokenize();

  // A preprocessing directive is outside the language the frontend models: the
  // parser drops it (ParseResult::directiveCount exists to say so), and nothing
  // downstream can print one back. Regenerating from the AST would delete the
  // guard and revive the code it protects -- `#if 0` becoming the live body.
  // The lexer token is the authority for "is this a directive" (a `#` inside a
  // string or a comment is ordinary text), so the region is passed through
  // verbatim. Checking before parsing is what makes a directive inside a
  // function body a skip rather than a parse error.
  for (const auto& token : tokens) {
    if (token.type == TokenType::PreprocessorDirective) {
      result.code = code;
      result.outcome = RegionOutcome::SkippedUnsupported;
      result.skipReason = "preprocessor directive at region line " +
                          std::to_string(token.line) + " ('" + token.text +
                          "') is not modelled by the frontend";
      return result;
    }
  }

  // 2. Parse: tokens → AST (FunctionDef, StructDef)
  Parser parser(tokens, options.config);
  auto parsed = parser.parseAll();

  // Nothing the tool models was parsed. Either the region is a declaration-only
  // / empty region, or it holds constructs outside the supported subset.
  if (parsed.functions.empty() && parsed.structDefs.empty() &&
      parsed.usingDecls.empty() && parsed.namespaces.empty()) {
    result.code = code;
    result.outcome = RegionOutcome::SkippedUnsupported;
    if (parsed.skippedTopLevelTokens > 0) {
      result.skipReason =
          "unmodeled top-level construct starting at line " +
          std::to_string(parsed.firstSkippedLine) + " ('" +
          parsed.firstSkippedText + "')";
    } else {
      result.skipReason =
          "no function/struct/using/namespace parsed (unsupported or "
          "declaration-only region)";
    }
    return result;
  }

  // Something parsed, but the parser also skipped a top-level construct it does
  // not model. Regenerating the code from `functions`/`structDefs` would drop
  // that construct, so pass the whole region through unchanged instead.
  if (parsed.skippedTopLevelTokens > 0) {
    result.code = code;
    result.outcome = RegionOutcome::SkippedUnsupported;
    result.skipReason =
        "region also contains an unmodeled top-level construct starting at "
        "line " +
        std::to_string(parsed.firstSkippedLine) + " ('" +
        parsed.firstSkippedText + "')";
    return result;
  }

  // ParseResult preserves the order inside each category but not the order
  // between categories, and the emitter below groups them by category. Emitting
  // a mixed region would therefore reorder declarations relative to their uses
  // (a namespace before the function it calls, a `using` alias before the struct
  // it names), which does not compile. Refuse it and keep the source verbatim.
  const std::string mixed = mixedTopLevelCategories(parsed);
  if (!mixed.empty()) {
    result.code = code;
    result.outcome = RegionOutcome::SkippedUnsupported;
    result.skipReason =
        "region mixes top-level constructs (" + mixed +
        "); regenerating them would reorder declarations relative to their uses";
    return result;
  }

  for (const auto& ns : parsed.namespaces) {
    const std::string nsMixed = mixedNamespaceCategories(*ns);
    if (nsMixed.empty()) continue;
    result.code = code;
    result.outcome = RegionOutcome::SkippedUnsupported;
    result.skipReason =
        "region mixes constructs inside " + nsMixed +
        "; regenerating them would reorder declarations relative to their uses";
    return result;
  }

  // Top-level using declarations
  for (auto& ud : parsed.usingDecls) {
    result.code += "using " + ud->aliasName + " = " + ud->underlyingType + ";\n";
  }

  BudgetStatus budget;

  // Namespaces: emit using declarations and optimize the contained
  // structs/functions, wrapping the result in the namespace.
  for (auto& ns : parsed.namespaces) {
    result.code += "namespace " + ns->name + " {\n";
    for (auto& ud : ns->usingDecls) {
      result.code +=
          "using " + ud->aliasName + " = " + ud->underlyingType + ";\n";
    }
    optimizeFunctionsAndStructs(ns->functions, ns->structDefs, options, result,
                                budget);
    result.code += "}\n";
    if (budget.exceeded) break;
  }

  // Top-level structs and functions
  if (!budget.exceeded) {
    optimizeFunctionsAndStructs(parsed.functions, parsed.structDefs, options,
                                result, budget);
  }

  // The expansion budget is a per-region refusal: partial output from earlier
  // functions would be neither the source nor a complete optimization, so the
  // whole region is passed through unchanged. It is a legal no-op (exit 0),
  // reported with a stable code so it does not look like success.
  if (budget.exceeded) {
    result.code = code;
    result.outcome = RegionOutcome::SkippedUnsupported;
    result.skipReason = budget.reason;
    result.costBefore = CostResult{};
    result.costAfter = CostResult{};
    result.functionCosts.clear();
  }

  return result;
}

}  // namespace cse::driver
