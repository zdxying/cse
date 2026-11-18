// Rule pin for the FLOP cost model's counting rule.
//
// The model charges each *reference* to a DAG node, not each distinct node:
// codegen re-prints a shared (unmaterialized) node at every use site, while a
// node CSE materialized reaches the IR as a single definition whose uses are
// cheap Variable references. The rule has flipped silently before -- the docs
// and the code disagreed on "per statement" vs "unique node" -- so this pins
// the observable numbers on shapes where the two rules differ. `totalNodes`
// stays the distinct-node count.
//
// The modules here are built but *not* optimized, so no CSE temporary is
// materialized: the raw hash-consed DAG is exactly the case where per-use-site
// counting and unique-node counting diverge.
//
// Loop extents are pinned too. A trip count is only meaningful when the bound
// is a finite integer: `i < 4.5` runs five times (i = 0..4), so the old
// truncation to 4 undercounted it while leaving `unknownLoops` at zero. A
// fractional or unrepresentable bound must instead be counted as an unknown
// loop, which marks the result a lower bound.
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_cost.cpp bin/libcse.a
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "analysis/cost_model.h"
#include "config/cse_config.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "lower/ir_builder.h"
#include "ir/ir_module.h"

namespace {

int failures = 0;

void expect(const char* what, long long got, long long want) {
  const bool ok = got == want;
  if (!ok) failures++;
  std::printf("%-56s got %lld want %lld  %s\n", what, got, want,
              ok ? "OK" : "FAIL");
}

// Cost of the single function in `src`, built but not optimized.
cse::CostResult costWith(const std::string& src, const cse::CSEConfig& cfg) {
  cse::Lexer lexer(src, cfg);
  const std::vector<cse::Token> tokens = lexer.tokenize();
  cse::Parser parser(tokens, cfg);
  cse::Parser::ParseResult parsed = parser.parseAll();
  cse::CostResult total;
  for (auto& f : parsed.functions) {
    cse::IRModule mod;
    cse::IRBuilder builder(&mod, cfg);
    builder.buildFunction(*f);
    total += cse::analyzeCost(mod, &cfg);
  }
  return total;
}

cse::CostResult cost(const std::string& src) {
  cse::CSEConfig cfg;
  return costWith(src, cfg);
}

}  // namespace

int main() {
  // 1. A node shared by two statements is charged per use site. `a + b` is
  //    hash-consed to one node referenced by both declarations, so it costs 2;
  //    `x + y` costs 1. Unique-node counting would report 2.
  {
    const std::string src =
        "double f(double a, double b) {"
        " double x = a + b; double y = a + b; return x + y; }";
    const cse::CostResult r = cost(src);
    expect("shared node across statements counts per use site", r.flops, 3);
    expect("... and is still one distinct node", r.totalNodes, 6);
    expect("... statements are charged once each", r.stmts, 4);
    expect("... declarations are charged once each", r.vars, 2);
    expect("... scalar statements load nothing", r.memOps, 0);
  }

  // 2. A materialized temporary is computed once: `t = a + b` costs 1 and the
  //    cheap `t + t` costs 1. This is the shape CSE produces, and why the rule
  //    is exact for optimized code too.
  {
    const std::string src =
        "double g(double a, double b) { double t = a + b; return t + t; }";
    const cse::CostResult r = cost(src);
    expect("materialized temporary is charged once", r.flops, 2);
    expect("... with one executed declaration", r.vars, 1);
    expect("... and three executed statements", r.stmts, 3);
  }

  // 3. The same subexpression twice in one statement is two references. The
  //    parser hash-conses `(a + b)` to one node, referenced twice by the outer
  //    add: 2 + 1 = 3. `totalNodes` stays 4 (a, b, a+b, outer).
  {
    const std::string src =
        "double h(double a, double b) { return (a + b) + (a + b); }";
    const cse::CostResult r = cost(src);
    expect("duplicate operand in one statement counts twice", r.flops, 3);
    expect("... and the duplicate is still one distinct node", r.totalNodes,
           4);
    expect("... a single return is two executed statements", r.stmts, 2);
    expect("... with no declarations", r.vars, 0);
  }

  // 4. Loop multiplicity scales a reference by the trip count: the body's one
  //    `a + b` and the one `++i` are each charged once per iteration (4).
  {
    const std::string src =
        "double k(double a, double b) {"
        " for (int i = 0; i < 4; ++i) { a = a + b; } return a; }";
    const cse::CostResult r = cost(src);
    expect("loop body is scaled by the trip count", r.flops, 8);
    expect("... statements are loop-scaled", r.stmts, 12);
    expect("... the counter is the only declaration", r.vars, 1);
    expect("... and a scalar loop loads nothing", r.memOps, 0);
    expect("... and is not an unknown loop", r.unknownLoops, 0);
  }

  // 5. A nest too large to enumerate is reported as unresolved. The documented
  //    contract (cost_model.h) is that a non-zero `unknownLoops` means `flops`
  //    is a *lower bound*; the old code returned the truncated product and left
  //    the counter at zero, so a 2e6-iteration loop printed "2 flops" with no
  //    indication that it was an approximation.
  {
    const std::string src =
        "double big(double a) {"
        " for (int i = 0; i < 2000000; ++i) { a = a + 1.0; } return a; }";
    const cse::CostResult r = cost(src);
    expect("an unenumerable loop is reported as unresolved", r.unknownLoops, 1);
    expect("... and its flops is a lower bound, not an overcount",
           r.flops <= 2000000 + 2, 1);
  }

  // 6. A resolvable loop is not flagged: the counter would become meaningless
  //    if every loop incremented it.
  {
    const std::string src =
        "double small(double a) {"
        " for (int i = 0; i < 1000; ++i) { a = a + 1.0; } return a; }";
    expect("a resolvable loop is not reported as unresolved",
           cost(src).unknownLoops, 0);
  }

  // 7. A fractional bound is not a trip count. `i < 4.5` runs five times
  //    (i = 0..4); truncating the bound to 4 would silently charge four. The
  //    loop must be reported instead, and the body charged once per enclosing
  //    execution (one iteration here) so `flops` is a lower bound.
  {
    const std::string src =
        "double frac(double a, double b) {"
        " for (int i = 0; i < 4.5; ++i) { a = a + b; } return a; }";
    const cse::CostResult r = cost(src);
    expect("a fractional loop bound is unresolved", r.unknownLoops, 1);
    expect("... and the result is a lower bound", r.flops, 2);
    expect("... with the body charged once", r.stmts, 6);
    expect("... and only the counter declared", r.vars, 1);
  }

  // 8. An integral-valued floating literal is still a real trip count: `4.0`
  //    iterates four times, exactly like `4`.
  {
    const std::string src =
        "double whole(double a, double b) {"
        " for (int i = 0; i < 4.0; ++i) { a = a + b; } return a; }";
    const cse::CostResult r = cost(src);
    expect("an integral float bound is resolved", r.unknownLoops, 0);
    expect("... and scaled by the trip count", r.flops, 8);
    expect("... loop-scaled statements", r.stmts, 12);
    expect("... and one executed declaration", r.vars, 1);
  }

  // 9. A bound beyond the enumeration cap is an unresolved loop even though it
  //    is integral: the truncated product would be a meaningless number, so the
  //    model charges the lower bound and reports the loop.
  {
    const std::string src =
        "double huge(double a, double b) {"
        " for (int i = 0; i < 1e16; ++i) { a = a + b; } return a; }";
    const cse::CostResult r = cost(src);
    expect("an over-cap integral bound is unresolved", r.unknownLoops, 1);
    expect("... and the result is a lower bound", r.flops, 2);
    expect("... with the body charged once", r.stmts, 6);
  }

  // 10. A constant bound is checked after evaluation, not just at the leaves:
  //     `9.0 / 2` is 4.5, which cannot be a trip count. The nested loop is
  //     charged once per execution of its enclosing loop (three times), which
  //     is still a lower bound of the real five-iteration inner body.
  {
    const std::string src =
        "double dep(double a, double b) {"
        " for (int n = 0; n < 3; ++n)"
        "   for (int j = 0; j < 9.0 / 2; ++j) { a = a + b; } return a; }";
    const cse::CostResult r = cost(src);
    expect("a fractional computed bound is unresolved", r.unknownLoops, 1);
    expect("... with the nested body charged per outer iteration", r.flops,
           12);
    expect("... statements follow the same scaling", r.stmts, 16);
    expect("... both counters and the accumulator are declared", r.vars, 4);
  }

  // 10b. A start that does not fit the integer model is unresolved, not 0.
  //      `i = 1e19; i < 2` runs zero times, but a truncated start would charge
  //      the body and report no unknown loop.
  {
    const std::string src =
        "double bad_start(double a, double b) {"
        " for (double i = 1e19; i < 2; ++i) { a = a + b; } return a; }";
    const cse::CostResult r = cost(src);
    expect("an out-of-range start is unresolved", r.unknownLoops, 1);
    expect("... and does not overcount the body", r.flops <= 4, 1);
  }

  // 10c. A fractional start changes the trip count when the step is negative
  //      (`2.5, 1.5, 0.5` is three iterations); truncating it to 2 gives two.
  {
    const std::string src =
        "double frac_start(double a, double b) {"
        " for (double i = 2.5; i > 0; --i) { a = a + b; } return a; }";
    expect("a fractional start is unresolved", cost(src).unknownLoops, 1);
  }

  // 10d. The trip count itself must not overflow: a span near the long long
  //      limits is unresolved rather than a wrapped number.
  {
    const std::string src =
        "double span(double a, double b) {"
        " for (double i = -9e18; i < 9e18; ++i) { a = a + b; } return a; }";
    const cse::CostResult r = cost(src);
    expect("an overflowing trip count is unresolved", r.unknownLoops, 1);
    expect("... and reports a lower bound", r.flops <= 4, 1);
  }

  // 11. Loads are charged per reference, loop-scaled; `p[i]` in a known
  //     three-iteration loop is three memory operations.
  {
    const std::string src =
        "double loads(double* p) { double s = 0.0;"
        " for (int i = 0; i < 3; ++i) { s = s + p[i]; } return s; }";
    const cse::CostResult r = cost(src);
    expect("loads are charged per use site", r.memOps, 3);
    expect("... the body and update are loop-scaled FLOPs", r.flops, 6);
    expect("... with loop-scaled statements", r.stmts, 11);
    expect("... and two executed declarations", r.vars, 2);
    expect("... scalar loads add no vector ops", r.vectorOps, 0);
  }

  // 12. Vector arithmetic is weighted by lane count and counted in vectorOps,
  //     using the same lane hooks the FreeLB profile supplies.
  {
    cse::CSEConfig lanes;
    lanes.vectorLanes = [](const std::string& type) {
      return type == "Vec3" ? 3 : 0;
    };
    lanes.binaryOpCost = [](cse::OpCode, int a, int b, long long& flops) {
      const int n = std::max(a, b);
      flops = n > 0 ? n : 1;
      return n > 0 ? n : 0;
    };
    const std::string src = "Vec3 vadd(Vec3 a, Vec3 b) { return a + b; }";
    const cse::CostResult r = costWith(src, lanes);
    expect("a vector add costs its lane count", r.flops, 3);
    expect("... and is counted as a vector operation", r.vectorOps, 1);
    expect("... vector operands load nothing", r.memOps, 0);
    expect("... with one return plus its block", r.stmts, 2);
    expect("... and no declarations", r.vars, 0);
  }

  std::printf(failures == 0 ? "\nALL COST-MODEL CHECKS PASSED\n"
                            : "\n%d COST-MODEL CHECK(S) FAILED\n",
              failures);
  return failures == 0 ? 0 : 1;
}
