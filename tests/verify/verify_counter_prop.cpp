// Shape checks for CounterPropPass nested-scope handling.
//
// The pass folds `tensor[i]` to `tensor[<const>]` using the straight-line
// constant counters known at that point. The bug this pins: it used to descend
// into a nested scope (a `for` body, an `if` branch, a bare block) still
// carrying the *enclosing* counter map, so
//
//   int i = 0;
//   for (int k = 0; k < n; ++k) { t[i] = a; ++i; }
//
// folded the body's `t[i]` to `t[0]` -- even though `i` changes every
// iteration. The fix seeds each nested scope with the counters valid at its
// *entry* (minus the names the scope may write) and never lets a nested write
// escape back out.
//
// The same entry-state rule applies to a loop's condition and update: they run
// once per iteration, after the init on the first pass and after the body on
// every later one. Rewriting them from the enclosing map folded the pre-loop
// counter into every iteration (`int j = 0; for (j = 2; k < t[j]; ++j)` emitted
// `t[0]`), so `rewriteStmt` seeds them from `entrySeedFor` too.
//
// `bin/cse` cannot isolate this: CounterProp is only injected as the
// post-algebra pass by the FreeLB emitter, not by `createDefault`, so this
// verifier drives `CounterPropPass` directly (vectorLocalName = nullptr).
//
// Build: g++ -std=c++17 -O2 -Isrc -Iplugins/freelb \
//   tests/verify/verify_counter_prop.cpp bin/libcse_freelb.a bin/libcse.a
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
#include "counter_prop.h"

namespace {

int failures = 0;

void expect(const char* what, bool ok, const std::string& detail = "") {
  if (!ok) failures++;
  std::printf("%-52s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok && !detail.empty()) std::printf("      generated:\n%s\n", detail.c_str());
}

// Build one function's IR, run ONLY the CounterPropPass, and check the two
// invariants the default-pipeline oracles cannot see (CounterProp is injected
// only by the FreeLB pipeline): it is idempotent, and it preserves the
// observable-effect multiset and order. Returns the emitted text for the case's
// own shape assertions.
struct RunResult {
  std::string out;
  bool idempotent = true;
  bool effects = true;
};

RunResult runCounterProp(const std::string& src, const char* label) {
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

    cse::CounterPropPass pass(nullptr);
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

// Count non-overlapping occurrences of `needle` in `hay`.
int count(const std::string& hay, const std::string& needle) {
  int n = 0;
  for (size_t p = hay.find(needle); p != std::string::npos;
       p = hay.find(needle, p + needle.size()))
    ++n;
  return n;
}

}  // namespace

int main() {
  {
    cse::CounterPropPass pass(nullptr);
    expect("counter-prop declares cross-statement reuse",
           pass.crossesStatements());
    expect("counter-prop preserves effects", pass.preservesEffects());
  }

  // 1. The regression. A counter written inside the loop is not constant
  //    across iterations, so the body's index must stay symbolic. Before the
  //    fix this emitted `t[0] = a` (every iteration clobbering element 0).
  {
    const std::string src =
        "double f(double* t, double a, int n) {"
        " int i = 0;"
        " for (int k = 0; k < n; ++k) { t[i] = a; ++i; }"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 1").out;
    expect("loop-written counter stays symbolic",
           has(out, "t[i]") && !has(out, "t[0]"), out);
  }

  // 2. A loop-invariant counter is still folded: the body does not write `i`,
  //    so it is constant at every iteration's entry.
  {
    const std::string src =
        "double f(double* t, double a, int n) {"
        " int i = 3;"
        " for (int k = 0; k < n; ++k) { t[i] = a; }"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 2").out;
    expect("loop-invariant counter folds", has(out, "t[3]") && !has(out, "t[i]"),
           out);
  }

  // 3. Straight-line sequential folding still works: each `++i` advances the
  //    known value for the following store.
  {
    const std::string src =
        "double f(double* t, double a) {"
        " int i = 0;"
        " t[i] = a;"
        " ++i;"
        " t[i] = a;"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 3").out;
    expect("straight-line folds t[0] then t[1]",
           has(out, "t[0]") && has(out, "t[1]") && !has(out, "t[i]"), out);
  }

  // 4. Copy-in: a bare nested block inherits the counters known at its entry.
  {
    const std::string src =
        "double f(double* t, double a) {"
        " int i = 2;"
        " { t[i] = a; }"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 4").out;
    expect("nested block inherits entry counter", has(out, "t[2]") && !has(out, "t[i]"),
           out);
  }

  // 5. A constant `if` is folded and its taken branch is processed like
  //    straight-line code -- so the entry counter folds there too.
  {
    const std::string src =
        "double f(double* t, double a) {"
        " int i = 1;"
        " if (1) { t[i] = a; }"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 5").out;
    expect("folded const-if inherits entry counter",
           has(out, "t[1]") && !has(out, "t[i]") && !has(out, "if"), out);
  }

  // 6. A write inside a nested block must not leak back out: the block's `i = 5`
  //    invalidates the enclosing knowledge, so the following `t[i]` stays
  //    symbolic. This is the mirror of case 4 -- the block gets the entry
  //    counter, but its result does not propagate.
  {
    const std::string src =
        "double f(double* t, double a) {"
        " int i = 1;"
        " { i = 5; }"
        " t[i] = a;"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 6").out;
    expect("nested block write does not leak out", has(out, "t[i]") && !has(out, "t[1]"),
           out);
  }

  // 7. Same for an `if` branch: a non-constant condition means the branch may or
  //    may not run, so its write to the counter must invalidate it afterward.
  {
    const std::string src =
        "double f(double* t, double a, int c) {"
        " int i = 1;"
        " if (c) { i = 7; }"
        " t[i] = a;"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 7").out;
    expect("if-branch write does not leak out", has(out, "t[i]") && !has(out, "t[1]"),
           out);
  }

  // 8. Each branch of a runtime `if` folds from the same entry state (case 4's
  //    copy-in, applied to both arms). A store that folded one arm's index from
  //    the other's write would show up as a mismatched count here.
  {
    const std::string src =
        "double f(double* t, double a, int c) {"
        " int i = 6;"
        " if (c) { t[i] = a; } else { t[i] = a; }"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 8").out;
    expect("both branches fold from entry state",
           count(out, "t[6]") == 2 && !has(out, "t[i]"), out);
  }

  // 9. A write inside a declaration initializer must invalidate the counter it
  //    writes: `double z = ++i;` advances `i`, so the following store folds to
  //    t[1], not the stale t[0].
  {
    const std::string src =
        "double f(double* t, double a) {"
        " int i = 0;"
        " t[i] = a;"
        " double z = ++i;"
        " t[i] = a;"
        " return z;"
        "}";
    const std::string out = runCounterProp(src, "case 9").out;
    // First store folds to t[0]; the second, after `++i`, must be t[1].
    expect("decl-init write advances the counter",
           count(out, "t[0]") == 1 && count(out, "t[1]") == 1, out);
  }

  // 10. A write through a reference must invalidate its referent: `r = 2`
  //     changes `i`, so the following store stays symbolic (it used to fold to
  //     the stale t[0]).
  {
    const std::string src =
        "double f(double* t, double a) {"
        " int i = 0;"
        " int& r = i;"
        " t[i] = a;"
        " r = 2;"
        " t[i] = a;"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 10").out;
    // First store folds to t[0]; the second must stay symbolic (not the stale
    // t[0]).
    expect("alias write invalidates the referent",
           count(out, "t[0]") == 1 && has(out, "t[i]"), out);
  }

  // 11. An increment through a reference advances the referent, so the following
  //     store must not fold to the stale t[0].
  {
    const std::string src =
        "double f(double* t, double a) {"
        " int i = 0;"
        " int& r = i;"
        " t[i] = a;"
        " ++r;"
        " t[i] = a;"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 11").out;
    expect("reference increment invalidates the referent",
           count(out, "t[0]") == 1 && has(out, "t[i]"), out);
  }

  // 12. Folding a constant `if` keeps the effects of the taken branch. The
  //     untaken branch is unreachable, so dropping *its* effects is correct;
  //     the effect oracle is static and cannot model that, so this case keeps
  //     the call in the taken branch where the multiset must be preserved.
  {
    const std::string src =
        "double f(double a) {"
        " if (1) { g(a); }"
        " return a;"
        "}";
    const std::string out = runCounterProp(src, "case 12").out;
    expect("folded const-if keeps the taken call",
           has(out, "g(a)") && !has(out, "if"), out);
  }

  // 13. A loop-init assignment rewrites a counter that the condition then uses.
  //     `rewriteStmt` used to rewrite cond/update from the enclosing map without
  //     applying the init, so the pre-loop value (j=0) was folded into every
  //     iteration: `for (j = 2; k < t[j]; ++j)` emitted `t[0]`. The condition
  //     and update must be seeded from the loop's entry state instead.
  {
    const std::string src =
        "double f(double* t, int k) {"
        " int j = 0;"
        " for (j = 2; k < t[j]; ++j) { t[j] = 0.0; }"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 13").out;
    expect("init-assigned counter stays symbolic in the condition",
           has(out, "t[j]") && !has(out, "t[0]"), out);
  }

  // 14. The mirror: a counter the loop does not write is still constant in the
  //     condition. The entry seed must not become "erase everything".
  {
    const std::string src =
        "double f(double* t, int k) {"
        " int i = 2; int j = 0;"
        " for (j = 0; k < t[i]; ++j) { t[j] = 0.0; }"
        " return 0;"
        "}";
    const std::string out = runCounterProp(src, "case 14").out;
    expect("loop-invariant condition counter still folds",
           has(out, "t[2]") && !has(out, "t[i]"), out);
  }

  std::printf(failures == 0 ? "\nALL COUNTER-PROP CHECKS PASSED\n"
                            : "\n%d COUNTER-PROP CHECK(S) FAILED\n",
              failures);
  return failures == 0 ? 0 : 1;
}
