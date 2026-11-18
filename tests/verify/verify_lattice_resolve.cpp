// Plugin-level checks for the FreeLB lattice resolver, without a FreeLB
// checkout.
//
// `tests/verify/check_lattice.py` compares the engine's hardcoded tables against
// FreeLB's `src/lbm/lattice_set.h` when a checkout is present. This verifier is
// the checkout-free half: it pins the D2Q9/D3Q19 direction and weight tables to
// the canonical LBM values and, more importantly, pins the *resolution
// behaviour* the `.ur.h` generator depends on:
//
//   - `latset::c<LatSet>(k)[i]` resolves through the per-latset alias to the
//     configured set (the generator passes alias "LatSet" + the set name);
//   - `latset::w<LatSet>(k)` becomes the canonical weight, carried symbolically
//     with the representative index of its weight group;
//   - a call the alias and the set name cannot identify stays unresolved;
//   - `CSEConfig::vectorLocalName` turns a lowered vector local indexed by a now
//     constant index (`v[1]`) into the scalar local (`v_1`), which is why the
//     generator hands `createFreeLBConfig()`'s hook to `CounterPropPass`.
//
// Build (mirrors verify_counter_prop.cpp; the plugin library is required):
//   g++ -std=c++17 -O2 -Isrc -Iplugins/freelb tests/verify/verify_lattice_resolve.cpp
//       bin/libcse_freelb.a bin/libcse.a -o v_lattice_resolve
#include <cmath>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include "backend/codegen.h"
#include "config.h"
#include "config/cse_config.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "ir/dag_node.h"
#include "ir/ir_module.h"
#include "ir/statement.h"
#include "lattice_resolve.h"
#include "counter_prop.h"
#include "lower/ir_builder.h"
#include "passes/pipeline.h"

namespace {

int failures = 0;

void expect(const char* what, bool ok, const std::string& detail = "") {
  if (!ok) ++failures;
  std::printf("%-56s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok && !detail.empty()) std::printf("      %s\n", detail.c_str());
}

// Canonical tables, independent of plugins/freelb/lattice_resolve.cpp. Written
// row-major: `c[k * d + i]` is component i of direction k; `w[k]` its weight.
struct LatExpect {
  const char* name;
  int d;
  int q;
  const int* c;
  const double* w;
};

const int kD2Q9c[] = {0, 0, 1, 0, -1, 0, 0, 1,  0, -1,
                      1, 1, -1, -1, 1, -1, -1, 1};
const double kD2Q9w[] = {4.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0,
                         1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0};

const int kD3Q19c[] = {
    0, 0, 0,  1, 0, 0,  -1, 0, 0,  0, 1, 0,  0, -1, 0,  0, 0, 1,  0, 0, -1,
    1, 1, 0,  -1, -1, 0, 1, 0, 1,  -1, 0, -1, 0, 1, 1,  0, -1, -1, 1, -1, 0,
    -1, 1, 0, 1, 0, -1, -1, 0, 1,  0, 1, -1, 0, -1, 1};
const double kD3Q19w[] = {
    1.0 / 3.0,  1.0 / 18.0, 1.0 / 18.0, 1.0 / 18.0, 1.0 / 18.0,
    1.0 / 18.0, 1.0 / 18.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0,
    1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0,
    1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0};

const LatExpect kSets[] = {{"D2Q9", 2, 9, kD2Q9c, kD2Q9w},
                           {"D3Q19", 3, 19, kD3Q19c, kD3Q19w}};

const cse::DAGNode* onlyReturnValue(const cse::IRModule& mod) {
  if (!mod.body || mod.body->kind != cse::StmtIRKind::Block) return nullptr;
  const auto* block = static_cast<const cse::BlockIR*>(mod.body.get());
  if (block->stmts.size() != 1) return nullptr;
  const auto* ret = block->stmts[0].get();
  if (ret->kind != cse::StmtIRKind::Return) return nullptr;
  return static_cast<const cse::ReturnIR*>(ret)->value;
}

struct Resolved {
  bool found = false;   // the expression collapsed to a constant
  double value = 0.0;
  std::string symbol;
};

// Parse `return <expr>;`, build IR with the FreeLB profile for `lat`, run the
// resolver exactly the way the generator does (alias "LatSet", the set name),
// and report what the returned expression became.
Resolved resolveExpr(const LatExpect& lat, const std::string& expr) {
  cse::freelb::LatticeConfig latCfg{"LatSet", lat.name, lat.d, lat.q,
                                    1.0 / 3.0};
  cse::CSEConfig cfg = cse::freelb::createFreeLBConfig(latCfg);
  Resolved out;
  try {
    const std::string src = "double f() { return " + expr + "; }";
    cse::Lexer lexer(src, cfg);
    std::vector<cse::Token> tokens = lexer.tokenize();
    cse::Parser parser(tokens, cfg);
    auto parsed = parser.parseAll();
    if (parsed.functions.empty()) return out;
    cse::IRModule mod;
    cse::IRBuilder builder(&mod, cfg);
    builder.buildFunction(*parsed.functions[0]);
    auto pass = cse::freelb::createLatticeResolvePass("LatSet", lat.name);
    pass->run(mod);
    const cse::DAGNode* value = onlyReturnValue(mod);
    if (value && value->kind == cse::NodeKind::Constant) {
      out.found = true;
      out.value = value->constVal;
      out.symbol = value->symbol;
    }
  } catch (const std::exception& e) {
    std::printf("      parse error for '%s': %s\n", expr.c_str(), e.what());
  }
  return out;
}

std::string resolveComponent(const LatExpect& lat, int k, int comp) {
  const std::string expr = "latset::c<LatSet>(" + std::to_string(k) + ")[" +
                           std::to_string(comp) + "]";
  Resolved r = resolveExpr(lat, expr);
  const double want = static_cast<double>(lat.c[k * lat.d + comp]);
  if (!r.found)
    return expr + " did not resolve to a constant (wanted " +
           std::to_string(want) + ")";
  if (r.value != want)
    return expr + " resolved to " + std::to_string(r.value) + ", wanted " +
           std::to_string(want);
  return "";
}

std::string resolveWeight(const LatExpect& lat, int k) {
  Resolved r = resolveExpr(lat, "latset::w<LatSet>(" + std::to_string(k) + ")");
  if (!r.found)
    return "w(" + std::to_string(k) + ") did not resolve to a constant";
  if (std::fabs(r.value - lat.w[k]) > 1e-15)
    return "w(" + std::to_string(k) + ") resolved to " + std::to_string(r.value) +
           ", wanted " + std::to_string(lat.w[k]);
  // The resolver emits every weight symbolically, with the first index of its
  // weight group so equal weights share one node. `force.h` relies on that
  // sharing for its CSE, so a changed representative is a real regression.
  int rep = k;
  for (int j = 0; j < k; ++j) {
    if (lat.w[j] == lat.w[k]) {
      rep = j;
      break;
    }
  }
  const std::string suffix = "(" + std::to_string(rep) + ")";
  if (r.symbol.size() < suffix.size() ||
      r.symbol.compare(r.symbol.size() - suffix.size(), suffix.size(), suffix) != 0)
    return "w(" + std::to_string(k) + ") symbol '" + r.symbol +
           "' does not end in the group representative " + suffix;
  return "";
}

// One pipeline run mirroring the generator: default stages, lattice resolve at
// AfterUnroll, CounterProp at AfterAlgebra with (or without) the vector-local
// naming hook. Returns the emitted body.
std::string emitLoweredVectorLocal(const LatExpect& lat, bool withHook) {
  cse::freelb::LatticeConfig latCfg{"LatSet", lat.name, lat.d, lat.q,
                                    1.0 / 3.0};
  cse::CSEConfig cfg = cse::freelb::createFreeLBConfig(latCfg);
  // The generator enables vector lowering for every shape except the CELL one.
  cfg.lowerVectors = true;
  const std::string src =
      "double f(const Vector<T, LatSet::d> &u, double &out) {"
      " Vector<T, LatSet::d> v = u * 2.0;"
      " for (unsigned int i = 0; i < LatSet::d; ++i) { out = out + v[i]; }"
      " return out;"
      "}";
  try {
    cse::Lexer lexer(src, cfg);
    std::vector<cse::Token> tokens = lexer.tokenize();
    cse::Parser parser(tokens, cfg);
    auto parsed = parser.parseAll();
    if (parsed.functions.empty()) return "<no function parsed>";
    cse::IRModule mod;
    cse::IRBuilder builder(&mod, cfg);
    builder.buildFunction(*parsed.functions[0]);
    cse::PipelineBuilder pipeline(cfg, false);
    pipeline.insert(cse::PipelineStage::AfterUnroll,
                    cse::freelb::createLatticeResolvePass("LatSet", lat.name));
    if (withHook) {
      pipeline.insert(cse::PipelineStage::AfterAlgebra,
                      cse::createCounterPropPass(cfg.vectorLocalName));
    }
    auto pm = pipeline.build();
    pm.runAll(mod);
    cse::CodeGen codegen;
    return codegen.generateBody(mod, 2);
  } catch (const std::exception& e) {
    return std::string("<error: ") + e.what() + ">";
  }
}

bool has(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

}  // namespace

int main() {
  // The tables the generator resolves against, component by component.
  for (const auto& lat : kSets) {
    std::string problems;
    for (int k = 0; k < lat.q && problems.empty(); ++k)
      for (int comp = 0; comp < lat.d && problems.empty(); ++comp)
        problems = resolveComponent(lat, k, comp);
    expect((std::string(lat.name) + " c(k)[i] table").c_str(),
           problems.empty(), problems);

    problems.clear();
    for (int k = 0; k < lat.q && problems.empty(); ++k)
      problems = resolveWeight(lat, k);
    expect((std::string(lat.name) + " w(k) table and weight grouping").c_str(),
           problems.empty(), problems);

    // A lattice call neither the alias nor the set name identifies must stay
    // unresolved: resolving it would silently pick a table for a template
    // parameter the generator has no instantiation context for.
    Resolved unknown = resolveExpr(lat, "latset::c<T>(1)[0]");
    expect((std::string(lat.name) + " unresolved alias stays symbolic").c_str(),
           !unknown.found,
           "latset::c<T>(1)[0] collapsed to " + std::to_string(unknown.value));
  }

  // vectorLocalName is the hook the generator hands to CounterPropPass.
  {
    cse::CSEConfig cfg = cse::freelb::createFreeLBConfig();
    expect("vectorLocalName maps base+index to base_index",
           cfg.vectorLocalName && cfg.vectorLocalName("u_value", 2) == "u_value_2" &&
               cfg.vectorLocalName("v", 0) == "v_0",
           cfg.vectorLocalName ? cfg.vectorLocalName("u_value", 2) : "<unset>");
  }

  // With the hook, a lowered vector local indexed by a constant is renamed to
  // its component scalar; without it the same pipeline leaves `v[1]`. The
  // generator passes the hook (ur_emit.cpp, `createCounterPropPass`), so this is
  // the difference between `v_1` and `v[1]` in the emitted `.ur.h`.
  for (const auto& lat : kSets) {
    const std::string with = emitLoweredVectorLocal(lat, /*withHook=*/true);
    std::string problems;
    for (int i = 0; i < lat.d && problems.empty(); ++i) {
      const std::string want = "v_" + std::to_string(i);
      if (!has(with, want)) problems = "missing " + want;
    }
    if (has(with, "v[")) problems = "an index survived as v[...]";
    expect((std::string(lat.name) + " lowered vector local resolves via hook").c_str(),
           problems.empty(), problems + "\n" + with);
    const std::string without = emitLoweredVectorLocal(lat, /*withHook=*/false);
    expect((std::string(lat.name) + " without the hook the index stays v[1]").c_str(),
           has(without, "v[1]"), without);
  }

  if (failures != 0) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("ALL LATTICE-RESOLVE CHECKS PASSED\n");
  return 0;
}
