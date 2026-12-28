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
#include <memory>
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
std::string runLoweredVectorPipeline(const LatExpect& lat,
                                     const std::string& src, bool withHook,
                                     bool dropValueTypeHook = false) {
  cse::freelb::LatticeConfig latCfg{"LatSet", lat.name, lat.d, lat.q,
                                    1.0 / 3.0};
  cse::CSEConfig cfg = cse::freelb::createFreeLBConfig(latCfg);
  // The generator enables vector lowering for every shape except the CELL one.
  cfg.lowerVectors = true;
  if (dropValueTypeHook) cfg.valueTypeOf = nullptr;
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

std::string emitLoweredVectorLocal(const LatExpect& lat, bool withHook) {
  const std::string src =
      "double f(const Vector<T, LatSet::d> &u, double &out) {"
      " Vector<T, LatSet::d> v = u * 2.0;"
      " for (unsigned int i = 0; i < LatSet::d; ++i) { out = out + v[i]; }"
      " return out;"
      "}";
  return runLoweredVectorPipeline(lat, src, withHook);
}

std::string emitLocalVectorAccum(const LatExpect& lat) {
  const std::string src =
      "double f(const Vector<T, LatSet::d> &a, const T rho,"
      " Vector<T, LatSet::d> &out) {"
      " Vector<T, LatSet::d> u{};"
      " u += a * 2.0;"
      " u /= rho;"
      " out = u;"
      " return u[0];"
      "}";
  return runLoweredVectorPipeline(lat, src, /*withHook=*/true);
}

std::string emitLocalVectorDynamicIndex(const LatExpect& lat) {
  const std::string src =
      "double g(const Vector<T, LatSet::d> &a, unsigned int k, const T f,"
      " Vector<T, LatSet::d> &out) {"
      " Vector<T, LatSet::d> u{};"
      " u += a;"
      " u[k] += f * T{0.5};"
      " out[k] = u[k];"
      " return u[0];"
      "}";
  return runLoweredVectorPipeline(lat, src, /*withHook=*/true);
}

std::string emitTypedVectorLane(const LatExpect& lat) {
  const std::string src =
      "double t() {"
      " Vector<double, 3> v{};"
      " v[0] += 1.0;"
      " return v[0];"
      "}";
  return runLoweredVectorPipeline(lat, src, /*withHook=*/true);
}

std::string emitFallbackVectorLane(const LatExpect& lat) {
  const std::string src =
      "double t() {"
      " Vector<T, LatSet::d> u{};"
      " u[0] += 1.0;"
      " return u[0];"
      "}";
  return runLoweredVectorPipeline(lat, src, /*withHook=*/true,
                                  /*dropValueTypeHook=*/true);
}

std::string emitVectorReferenceLocal(const LatExpect& lat) {
  const std::string src =
      "double r(Vector<T, LatSet::d> &src) {"
      " Vector<T, LatSet::d> &u = src;"
      " u[0] += 1.0;"
      " return u[0] + src[0];"
      "}";
  return runLoweredVectorPipeline(lat, src, /*withHook=*/true);
}

std::string emitLocalVectorNameCollision(const LatExpect& lat) {
  const std::string src =
      "double c(double u_0) {"
      " Vector<T, LatSet::d> u{};"
      " u[0] += 1.0;"
      " return u[0] + u_0;"
      "}";
  return runLoweredVectorPipeline(lat, src, /*withHook=*/true);
}

std::string emitLocalVectorCallArgument(const LatExpect& lat) {
  const std::string src =
      "double p() {"
      " Vector<T, LatSet::d> u{};"
      " u[0] += 1.0;"
      " return consume(u);"
      "}";
  return runLoweredVectorPipeline(lat, src, /*withHook=*/true);
}

std::string emitLocalVectorSelfIndex(const LatExpect& lat) {
  const std::string src =
      "double s() {"
      " Vector<T, LatSet::d> u{};"
      " u[1] = 2.0;"
      " u[u[0]] = 1.0;"
      " return u[0] + u[1];"
      "}";
  return runLoweredVectorPipeline(lat, src, /*withHook=*/true);
}

// CounterProp maps a constant ArrayAccess on a lowered vector local (`v[1]`) to
// its component scalar (`v_1`) only when the hook is supplied. Build that IR
// directly so the hook contract stays pinned independent of how the builder
// chooses to emit local-vector indexing.
std::string emitConstantArrayIndexHook(const LatExpect& lat, bool withHook) {
  cse::freelb::LatticeConfig latCfg{"LatSet", lat.name, lat.d, lat.q,
                                    1.0 / 3.0};
  cse::CSEConfig cfg = cse::freelb::createFreeLBConfig(latCfg);
  cse::IRModule mod;
  auto block = std::make_unique<cse::BlockIR>();
  for (int i = 0; i < lat.d; ++i) {
    auto d = std::make_unique<cse::VarDeclIR>();
    d->type = "double";
    d->name = "v_" + std::to_string(i);
    d->init = mod.createConst(i + 1.0);
    block->stmts.push_back(std::move(d));
  }
  auto assign = std::make_unique<cse::AssignIR>();
  assign->target = "out";
  assign->value = mod.createArrayAccess(
      mod.getVar("v"), mod.createConst(1, "1"), /*shareable=*/false);
  block->stmts.push_back(std::move(assign));
  mod.body = std::move(block);
  auto pass = cse::createCounterPropPass(withHook ? cfg.vectorLocalName
                                                  : nullptr);
  pass->run(mod);
  cse::CodeGen codegen;
  return codegen.generateBody(mod, 2);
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
    expect("valueTypeOf maps vector lanes and scalar refs",
           cfg.valueTypeOf &&
               cfg.valueTypeOf("Vector<T, LatSet::d>&") == "T" &&
               cfg.valueTypeOf("const double&") == "double",
           cfg.valueTypeOf
               ? cfg.valueTypeOf("Vector<T, LatSet::d>&") + "/" +
                     cfg.valueTypeOf("const double&")
               : "<unset>");
  }

  // With the hook, a constant-index ArrayAccess on a lowered vector local is
  // renamed to its component scalar; without it the same IR leaves `v[1]`.
  // The generator passes the hook (ur_emit.cpp, `createCounterPropPass`), so
  // this is the difference between `v_1` and `v[1]` in the emitted `.ur.h`.
  for (const auto& lat : kSets) {
    const std::string with = emitConstantArrayIndexHook(lat, /*withHook=*/true);
    expect((std::string(lat.name) + " CounterProp hook resolves v[1] -> v_1").c_str(),
           has(with, "out = v_1;") && !has(with, "v[1]"), with);
    const std::string without =
        emitConstantArrayIndexHook(lat, /*withHook=*/false);
    expect((std::string(lat.name) + " without the hook the index stays v[1]").c_str(),
           has(without, "out = v[1];"), without);
  }

  // A loop-indexed local vector still resolves component-wise once the loop
  // unrolls, with or without the hook.
  for (const auto& lat : kSets) {
    const std::string with = emitLoweredVectorLocal(lat, /*withHook=*/true);
    std::string problems;
    for (int i = 0; i < lat.d && problems.empty(); ++i) {
      const std::string want = "v_" + std::to_string(i);
      if (!has(with, want)) problems = "missing " + want;
    }
    if (has(with, "v[")) problems = "an index survived as v[...]";
    expect((std::string(lat.name) + " loop-indexed vector local resolves").c_str(),
           problems.empty(), problems + "\n" + with);
    const std::string without = emitLoweredVectorLocal(lat, /*withHook=*/false);
    expect((std::string(lat.name) + " local vector resolves without the hook").c_str(),
           !has(without, "v["), without);
  }

  // Local `Vector u{}` declarations lower per lane: scalar `{}` initialization
  // broadcasts to every lane, compound assignment and division are per
  // component, and assigning the local to a parameter writes every lane.
  for (const auto& lat : kSets) {
    const std::string out = emitLocalVectorAccum(lat);
    std::string problems;
    if (has(out, "Vector<T , LatSet :: d > u =") || has(out, "> u = 0"))
      problems = "local vector was not lowered";
    else if (has(out, "u = u +") || has(out, "u = u /"))
      problems = "scalar-broadcast vector assignment survived";
    for (int i = 0; i < lat.d && problems.empty(); ++i) {
      if (!has(out, "out[" + std::to_string(i) + "] ="))
        problems = "missing out[" + std::to_string(i) + "] assignment";
    }
    expect((std::string(lat.name) + " local Vector u{} lowers per lane").c_str(),
           problems.empty(), problems + "\n" + out);
  }

  // A runtime index into a lowered vector local selects/updates one lane
  // instead of leaving an undeclared `u[k]` behind.
  for (const auto& lat : kSets) {
    const std::string out = emitLocalVectorDynamicIndex(lat);
    std::string problems;
    if (has(out, "u[k]")) problems = "undeclared local vector index survived";
    else if (!has(out, "k == 0") ||
             !has(out, "k == " + std::to_string(lat.d - 1)))
      problems = "lane selector missing";
    expect((std::string(lat.name) + " dynamic local-vector index selects lanes").c_str(),
           problems.empty(), problems + "\n" + out);
  }

  // The lane value type comes from valueTypeOf (hook) or declaredValueType
  // (plain scalar fallback); the historical "T" is the last fallback.
  for (const auto& lat : kSets) {
    const std::string typed = emitTypedVectorLane(lat);
    expect((std::string(lat.name) + " vector lane uses hooked value type").c_str(),
           has(typed, "double v_0 = 0"), typed);
    const std::string fallback = emitFallbackVectorLane(lat);
    expect((std::string(lat.name) + " vector lane keeps T fallback").c_str(),
           has(fallback, "T u_0 = 0"), fallback);
  }

  // A local reference to a vector is another name for caller storage: it must
  // not be lowered into per-lane copies (the write would stay on the copy).
  for (const auto& lat : kSets) {
    const std::string out = emitVectorReferenceLocal(lat);
    const std::string problems =
        has(out, "& u = src;") && has(out, "u[0] += 1.0;") &&
                has(out, "u[0]") && has(out, "src[0]")
            ? ""
            : "reference local was copied or its store dropped";
    expect((std::string(lat.name) + " vector reference local stays an alias").c_str(),
           problems.empty(), problems + "\n" + out);
  }

  // Synthetic component names avoid reserved source spellings and never enter
  // the source-name scopes: a parameter `u_0` keeps meaning the parameter.
  for (const auto& lat : kSets) {
    const std::string out = emitLocalVectorNameCollision(lat);
    const std::string problems =
        has(out, "return u_0 + ") && has(out, "u_0_1") &&
                !has(out, "u_0__s")
            ? ""
            : "component name captured or collided with source u_0";
    expect((std::string(lat.name) + " vector component name avoids source names").c_str(),
           problems.empty(), problems + "\n" + out);
  }

  // A lowered vector local has no whole object to pass; reject with a
  // diagnosable error instead of building a DAG with a null call operand.
  for (const auto& lat : kSets) {
    const std::string out = emitLocalVectorCallArgument(lat);
    const std::string problems =
        has(out, "<error:") && has(out, "lowered vector local")
            ? ""
            : "passing a lowered local vector to a call was not rejected";
    expect((std::string(lat.name) + " lowered local vector call arg rejected").c_str(),
           problems.empty(), problems + "\n" + out);
  }

  // Duplicating a runtime index across lane updates is unsafe when the index
  // reads the vector being updated (lane 0 changes the value lane 1 tests).
  for (const auto& lat : kSets) {
    const std::string out = emitLocalVectorSelfIndex(lat);
    const std::string problems =
        has(out, "<error:") && has(out, "vector being updated")
            ? ""
            : "self-referential vector index was accepted";
    expect((std::string(lat.name) + " self-referential vector index rejected").c_str(),
           problems.empty(), problems + "\n" + out);
  }

  if (failures != 0) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("ALL LATTICE-RESOLVE CHECKS PASSED\n");
  return 0;
}
