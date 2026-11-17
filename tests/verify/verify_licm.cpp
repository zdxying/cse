// LICM safety and shape oracle.
//
// LICMPass hoists an invariant out of a loop that survived LoopUnroll. This
// verifier drives the pass directly (no other pass), so the shape it sees is the
// pass's own decision, not a later algebraic rewrite:
//
//   * `basic` hoists the whole `a*b + a*b` before the loop;
//   * `guarded` hoists the whole `k ? a*b : 0.0` (the guard stays inside the
//     temporary, so the arm is still conditional);
//   * `trap` does not hoist `1.0 / k` (not speculatable: the loop may not run);
//   * `written` does not hoist `t*b` (t is written in the loop);
//   * `local` does not hoist `t*b` (t is declared inside the loop and would
//     leave its scope).
//
// Each case also checks that the pass is idempotent and preserves the effect
// multiset and order, and the pass-level declarations used by the contract
// oracle.
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_licm.cpp bin/libcse.a
#include <cstdio>
#include <string>
#include <vector>

#include "analysis/effects.h"
#include "backend/codegen.h"
#include "config/cse_config.h"
#include "frontend/ast_emit.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "lower/ir_builder.h"
#include "ir/ir_module.h"
#include "ir/ir_printer.h"
#include "passes/licm.h"

namespace {

int failures = 0;

void expect(const char* what, bool ok, const std::string& detail = "") {
  if (!ok) ++failures;
  std::printf("%-58s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok && !detail.empty()) std::printf("      generated:\n%s\n", detail.c_str());
}

struct RunResult {
  std::string out;
  bool idempotent = true;
  bool effects = true;
};

RunResult runLicm(const std::string& src, const char* label) {
  cse::CSEConfig cfg;
  cse::Lexer lexer(src, cfg);
  std::vector<cse::Token> tokens = lexer.tokenize();
  cse::Parser parser(tokens, cfg);
  cse::Parser::ParseResult parsed = parser.parseAll();
  RunResult result;
  for (auto& f : parsed.functions) {
    cse::IRModule mod;
    cse::IRBuilder builder(&mod, cfg);
    builder.buildFunction(*f);

    const cse::EffectSignature before = cse::effectSignature(mod.body.get());
    const std::vector<std::string> beforeSeq =
        cse::effectSequence(mod.body.get());

    cse::LICMPass pass;
    pass.run(mod);
    const std::string once = cse::dumpModule(mod);
    const cse::EffectSignature after = cse::effectSignature(mod.body.get());
    const std::vector<std::string> afterSeq =
        cse::effectSequence(mod.body.get());

    pass.run(mod);
    if (cse::dumpModule(mod) != once) result.idempotent = false;
    if (!cse::effectViolation(before, after, /*mayDuplicate=*/false).empty() ||
        !cse::effectOrderViolation(beforeSeq, afterSeq,
                                   /*mayDuplicate=*/false)
             .empty()) {
      result.effects = false;
    }

    cse::CodeGen cg;
    result.out +=
        cg.generate(mod, {}, {}, cse::toEmitTemplateParams(f->templateParams));
  }

  const std::string idem = std::string(label) + " is idempotent";
  const std::string eff = std::string(label) + " preserves effects";
  expect(idem.c_str(), result.idempotent, result.out);
  expect(eff.c_str(), result.effects, result.out);
  return result;
}

bool has(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

// The first `_licm_` is before the loop and the loop body no longer contains the
// invariant expression.
bool hoistedBeforeLoop(const std::string& out, const std::string& expr) {
  const std::size_t loop = out.find("for (");
  if (loop == std::string::npos) return false;
  return out.substr(0, loop).find("_licm_") != std::string::npos &&
         out.substr(loop).find(expr) == std::string::npos;
}

}  // namespace

int main() {
  {
    cse::LICMPass pass;
    expect("LICM declares cross-statement reuse", pass.crossesStatements());
    expect("LICM preserves effects", pass.preservesEffects());
  }

  // 1. A maximal invariant expression moves out; the loop body uses a temporary.
  {
    const std::string src =
        "double f(double a, double b) {"
        " double s = 0.0;"
        " for (int i = 0; i < 100; ++i) { s += a * b + a * b; }"
        " return s;"
        "}";
    const std::string out = runLicm(src, "basic").out;
    expect("basic invariant is hoisted before the loop",
           hoistedBeforeLoop(out, "a * b"), out);
  }

  // 2. A division by a non-constant is not speculatable: the loop may run zero
  //    times, so it must not execute unconditionally.
  {
    const std::string src =
        "double f(double k, int n) {"
        " double s = 0.0;"
        " for (int i = 0; i < n; ++i) { s += 1.0 / k; }"
        " return s;"
        "}";
    const std::string out = runLicm(src, "trap").out;
    expect("non-speculatable division stays in the loop", !has(out, "_licm_"),
           out);
  }

  // 3. The candidate reads a variable written in the loop: not invariant.
  {
    const std::string src =
        "double f(double a, double b) {"
        " double t = 1.0;"
        " double s = 0.0;"
        " for (int i = 0; i < 100; ++i) { t = a; s += t * b; }"
        " return s;"
        "}";
    const std::string out = runLicm(src, "written").out;
    expect("a loop-written variable blocks hoisting", !has(out, "_licm_"), out);
  }

  // 4. The candidate reads a local declared in the loop body: hoisting would
  //    leave its scope.
  {
    const std::string src =
        "double f(double a, double b) {"
        " double s = 0.0;"
        " for (int i = 0; i < 100; ++i) { double t = a; s += t * b; }"
        " return s;"
        "}";
    const std::string out = runLicm(src, "local").out;
    expect("a body-local name blocks hoisting", !has(out, "_licm_"), out);
  }

  // 5. A whole ternary is hoistable: the temporary keeps the lazy arm, so the
  //    arm is still evaluated only when the condition selects it.
  {
    const std::string src =
        "double f(double a, double b, int k) {"
        " double s = 0.0;"
        " for (int i = 0; i < 100; ++i) { s += (k ? a * b : 0.0); }"
        " return s;"
        "}";
    const std::string out = runLicm(src, "guarded").out;
    expect("an invariant ternary is hoisted with its guard",
           hoistedBeforeLoop(out, "a * b") && has(out, "?"), out);
  }

  std::printf(failures == 0 ? "\nALL LICM CHECKS PASSED\n"
                            : "\n%d LICM CHECK(S) FAILED\n",
              failures);
  return failures == 0 ? 0 : 1;
}
