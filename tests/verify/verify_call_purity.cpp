// Call-classification oracle.
//
// IRBuilder::isPureCallee is the single authority that decides whether a Call
// node is interned and whether discarding it is observable. The distinction is
// not cosmetic: a pure call may be shared by CSE, an impure one may not. This
// verifier pins the boundary through the real builder:
//
//   * only a *qualified* free call may use the builtin math whitelist
//     (`std::sqrt` pure; bare `sqrt` / `max` impure);
//   * a member call never uses the whitelist (`s.sin(x)` impure);
//   * CSEConfig::isPureFunction is the project hook (a registered callee is
//     interned; an unregistered one stays impure);
//   * a pure call is interned (two occurrences are the same node), an impure
//     call is not;
//   * `hasObservableEffect(call) == !call->pure`.
//
// The registry is the ground truth. If a project marks a side-effecting callee
// pure, neither the IR nor the effect oracle can prove it wrong; this verifier
// pins the classifier and the factory invariant, not the registry's claims.
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_call_purity.cpp bin/libcse.a
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "analysis/purity.h"
#include "config/cse_config.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "lower/ir_builder.h"
#include "ir/ir_module.h"
#include "ir/stmt_walk.h"

namespace {
using namespace cse;

int failures = 0;

void expect(const char* what, bool ok, const std::string& detail = "") {
  if (!ok) ++failures;
  std::printf("%-62s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok && !detail.empty()) std::printf("      %s\n", detail.c_str());
}

struct Built {
  std::unique_ptr<IRModule> mod;
  std::vector<DAGNode*> calls;  // pre-order, one entry per occurrence
};

void collectCalls(DAGNode* n, std::vector<DAGNode*>& out) {
  if (!n) return;
  if (n->kind == NodeKind::Call) out.push_back(n);
  for (auto* op : n->operands) collectCalls(op, out);
}

bool buildCalls(const std::string& src, const CSEConfig& cfg, Built& out,
                std::string& err) {
  try {
    Lexer lexer(src, cfg);
    auto tokens = lexer.tokenize();
    Parser parser(tokens, cfg);
    auto res = parser.parseAll();
    if (res.functions.size() != 1) {
      err = "expected exactly one function";
      return false;
    }
    out.mod = std::make_unique<IRModule>();
    IRBuilder builder(out.mod.get(), cfg);
    builder.buildFunction(*res.functions.front());
    forEachExprDeep(out.mod->body.get(),
                    [&](DAGNode*& e) { collectCalls(e, out.calls); });
    return true;
  } catch (const std::exception& e) {
    err = e.what();
    return false;
  }
}

// Every call occurrence has the expected purity, and the corresponding
// observable-effect answer agrees with it.
bool purityMatches(const Built& b, bool pure) {
  if (b.calls.empty()) return false;
  for (const DAGNode* c : b.calls) {
    if (c->pure != pure) return false;
    if (hasObservableEffect(c) != !pure) return false;
  }
  return true;
}

void checkTwoCalls(const char* what, const std::string& src,
                   const CSEConfig& cfg, bool pure, bool interned) {
  Built b;
  std::string err;
  if (!buildCalls(src, cfg, b, err)) {
    expect(what, false, err);
    return;
  }
  const bool purity = purityMatches(b, pure);
  const bool count = b.calls.size() == 2;
  const bool identity = count && ((b.calls[0] == b.calls[1]) == interned);
  expect(what, purity && count && identity,
         "calls=" + std::to_string(b.calls.size()) +
             " pure=" + (purity ? "yes" : "no") +
             " interned=" + (identity ? "yes" : "no"));
}

void checkOneCall(const char* what, const std::string& src,
                  const CSEConfig& cfg, bool pure) {
  Built b;
  std::string err;
  if (!buildCalls(src, cfg, b, err)) {
    expect(what, false, err);
    return;
  }
  expect(what, b.calls.size() == 1 && purityMatches(b, pure));
}

}  // namespace

int main() {
  const CSEConfig conservative;

  // A member call never uses the builtin whitelist, even though `sin` is on it.
  checkTwoCalls("a member call named sin is impure",
                "double f(double x) { return s.sin(x) + s.sin(x); }",
                conservative, /*pure=*/false, /*interned=*/false);

  // A bare free call is not a qualified builtin: the user may define it.
  checkTwoCalls("a bare sqrt call is impure",
                "double f(double x) { return sqrt(x) + sqrt(x); }",
                conservative, false, false);
  checkOneCall("a bare max call is impure",
               "double f(double x) { return max(x, 1.0); }", conservative,
               false);

  // A qualified std:: call may use the whitelist, and pure calls are interned.
  checkTwoCalls("std::sqrt is pure and interned",
                "double f(double x) { return std::sqrt(x) + std::sqrt(x); }",
                conservative, true, true);

  // An unregistered callee is impure and not interned.
  checkTwoCalls("an unknown callee is impure and not interned",
                "double f(double x) { return g(x) + g(x); }", conservative,
                false, false);

  // The project hook decides: the same source flips with the registry.
  CSEConfig gPure;
  gPure.isPureFunction = [](const std::string& c) { return c == "g"; };
  checkTwoCalls("a registered-pure callee is pure and interned",
                "double f(double x) { return g(x) + g(x); }", gPure, true,
                true);

  CSEConfig onlyH;
  onlyH.isPureFunction = [](const std::string& c) { return c == "h"; };
  checkTwoCalls("an unregistered g stays impure",
                "double f(double x) { return g(x) + g(x); }", onlyH, false,
                false);

  // Mixed expression: one qualified builtin and one unknown call.
  {
    Built b;
    std::string err;
    if (!buildCalls("double f(double x) { return std::sqrt(x) + g(x); }",
                    conservative, b, err)) {
      expect("mixed qualified/unknown calls split by callee", false, err);
    } else {
      int pure = 0, impure = 0;
      for (const DAGNode* c : b.calls) (c->pure ? pure : impure)++;
      expect("mixed qualified/unknown calls split by callee",
             b.calls.size() == 2 && pure == 1 && impure == 1);
    }
  }

  std::printf(failures == 0 ? "\nALL CALL-PURITY CHECKS PASSED\n"
                            : "\n%d CALL-PURITY CHECK(S) FAILED\n",
              failures);
  return failures == 0 ? 0 : 1;
}
