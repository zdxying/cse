// Checks for LoopTargetLocalize (and, in later phases, the other loop alias
// promotion passes). Drives the real IRBuilder + pass pipeline on small
// regions and inspects the emitted code shape, with safety/rejection cases.
//
// Build: g++ -std=c++17 -O2 -Isrc tests/verify/verify_loop_promotion.cpp bin/libcse.a -o v_loop_promotion
#include <cstdio>
#include <string>
#include <vector>

#include "backend/codegen.h"
#include "config/cse_config.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "ir/ir_module.h"
#include "ir/ir_printer.h"
#include "lower/ir_builder.h"
#include "passes/loop_target_localize.h"
#include "passes/pass_manager.h"
#include "passes/read_materialize.h"

namespace {

int failures = 0;

void expect(const char* what, bool ok, const std::string& detail = "") {
  if (!ok) ++failures;
  std::printf("%-58s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok && !detail.empty()) std::printf("      %s\n", detail.c_str());
}

bool has(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

cse::CSEConfig noAliasConfig() {
  cse::CSEConfig cfg;
  cfg.noAlias = true;
  return cfg;
}

cse::CSEConfig vectorConfig() {
  cse::CSEConfig cfg = noAliasConfig();
  cfg.lowerVectors = true;
  cfg.vectorDim = 2;
  cfg.isVectorType = [](const std::string& t) {
    return t.find("Vector") != std::string::npos;
  };
  cfg.vectorLanes = [](const std::string& t) -> int {
    return t.find("Vector") != std::string::npos ? 2 : 0;
  };
  cfg.isVectorProducingCall = [](const std::string&) { return false; };
  cfg.valueTypeOf = [](const std::string& t) -> std::string {
    if (t.find("Vector") != std::string::npos) return "double";
    return cse::declaredValueType(t);
  };
  return cfg;
}

bool buildModule(const std::string& src, const cse::CSEConfig& cfg,
                 cse::IRModule& mod) {
  try {
    cse::Lexer lexer(src, cfg);
    std::vector<cse::Token> tokens = lexer.tokenize();
    cse::Parser parser(tokens, cfg);
    auto parsed = parser.parseAll();
    if (parsed.functions.empty()) return false;
    cse::IRBuilder builder(&mod, cfg);
    builder.buildFunction(*parsed.functions[0]);
    return true;
  } catch (const std::exception& e) {
    std::printf("      build error: %s\n", e.what());
    return false;
  }
}

std::string runPass(const std::string& src, const cse::CSEConfig& cfg,
                    bool twice = false) {
  cse::IRModule mod;
  if (!buildModule(src, cfg, mod)) return "<build error>";
  cse::LoopTargetLocalizePass pass(cfg, /*crossAliasable=*/!cfg.noAlias);
  pass.run(mod);
  if (twice) {
    const std::string once = cse::dumpModule(mod);
    pass.run(mod);
    const std::string again = cse::dumpModule(mod);
    if (once != again) return "<not idempotent>\n" + once + "\n---\n" + again;
  }
  cse::CodeGen cg;
  return cg.generateBody(mod, 2);
}

std::string runReadPass(const std::string& src, const cse::CSEConfig& cfg,
                        bool twice = false) {
  cse::IRModule mod;
  if (!buildModule(src, cfg, mod)) return "<build error>";
  cse::ReadMaterializePass pass(cfg, /*crossAliasable=*/!cfg.noAlias);
  pass.run(mod);
  if (twice) {
    const std::string once = cse::dumpModule(mod);
    pass.run(mod);
    const std::string again = cse::dumpModule(mod);
    if (once != again) return "<not idempotent>\n" + once + "\n---\n" + again;
  }
  cse::CodeGen cg;
  return cg.generateBody(mod, 2);
}

std::string runPipeline(const std::string& src, const cse::CSEConfig& cfg) {
  cse::IRModule mod;
  if (!buildModule(src, cfg, mod)) return "<build error>";
  auto pm = cse::PassManager::createDefault(cfg, false, nullptr, nullptr);
  pm.runAll(mod, false);
  cse::CodeGen cg;
  return cg.generateBody(mod, 2);
}

}  // namespace

int main() {
  const std::string scalarSrc =
      "double f(double& acc, int n) {"
      " for (int i = 0; i < n; ++i) { acc = acc + 1.0; }"
      " return acc;"
      "}";
  const std::string scalarOut = runPass(scalarSrc, noAliasConfig(), true);
  expect("scalar reference accumulator is localized",
         has(scalarOut, "double _acc_acc = acc;") &&
             has(scalarOut, "_acc_acc = _acc_acc + 1.0;") &&
             has(scalarOut, "acc = _acc_acc;"),
         scalarOut);
  const size_t declPos = scalarOut.find("_acc_acc = acc;");
  const size_t loopPos = scalarOut.find("for (");
  const size_t backPos = scalarOut.find("acc = _acc_acc;");
  expect("local declaration precedes loop and writeback follows",
         declPos != std::string::npos && loopPos != std::string::npos &&
             backPos != std::string::npos && declPos < loopPos &&
             loopPos < backPos,
         scalarOut);

  const std::string twoSrc =
      "double f(double& a, double& b, int n) {"
      " for (int i = 0; i < n; ++i) { a += 1.0; b *= 2.0; }"
      " return a + b;"
      "}";
  const std::string twoOut = runPass(twoSrc, noAliasConfig());
  expect("multiple reference targets localize together",
         has(twoOut, "_acc_a = _acc_a + 1.0;") &&
             has(twoOut, "_acc_b = _acc_b * 2.0;") &&
             has(twoOut, "a = _acc_a;") && has(twoOut, "b = _acc_b;"),
         twoOut);

  const std::string paramReadSrc =
      "double f(double& acc, const double* a, int n) {"
      " for (int i = 0; i < n; ++i) { acc += a[0]; }"
      " return acc;"
      "}";
  const std::string paramReadOut = runPass(paramReadSrc, noAliasConfig());
  expect("distinct parameter read stays promotable under noAlias",
         has(paramReadOut, "_acc_acc = acc;") &&
             has(paramReadOut, "_acc_acc = _acc_acc + a[0];"),
         paramReadOut);

  const std::string vectorSrc =
      "double f(Vector<double, 2>& u, double x, int n) {"
      " for (int i = 0; i < n; ++i) { u[0] += x; u[1] += x; }"
      " return u[0] + u[1];"
      "}";
  const std::string vectorOut = runPass(vectorSrc, vectorConfig());
  expect("vector lanes localize per lane",
         has(vectorOut, "double _acc_u_0 = u[0];") &&
             has(vectorOut, "double _acc_u_1 = u[1];") &&
             has(vectorOut, "_acc_u_0 += x;") &&
             has(vectorOut, "_acc_u_1 += x;") &&
             has(vectorOut, "u[0] = _acc_u_0;") &&
             has(vectorOut, "u[1] = _acc_u_1;"),
         vectorOut);

  // Rejection cases: the original loop must survive untouched.
  const std::string storeSrc =
      "double f(double& acc, int n) {"
      " for (int i = 0; i < n; ++i) { acc = 5.0; }"
      " return acc;"
      "}";
  const std::string storeOut = runPass(storeSrc, noAliasConfig());
  expect("plain non-update store is left alone",
         !has(storeOut, "_acc_") && has(storeOut, "acc = 5.0;"), storeOut);

  const std::string globalSrc =
      "double f(double& acc, int n) {"
      " for (int i = 0; i < n; ++i) { acc += g; }"
      " return acc;"
      "}";
  const std::string globalOut = runPass(globalSrc, noAliasConfig());
  expect("global read prevents localization",
         !has(globalOut, "_acc_"), globalOut);

  const std::string localPtrSrc =
      "double f(double* p, double& acc, int n) {"
      " double* q = p;"
      " for (int i = 0; i < n; ++i) { acc += q[0]; }"
      " return acc;"
      "}";
  const std::string localPtrOut = runPass(localPtrSrc, noAliasConfig());
  expect("local pointer alias prevents localization",
         !has(localPtrOut, "_acc_"), localPtrOut);

  const std::string callSrc =
      "double f(double& acc, int n) {"
      " for (int i = 0; i < n; ++i) { acc += 1.0; }"
      " return acc;"
      "}";
  expect("pass declares cross-statement and effect contracts",
         cse::LoopTargetLocalizePass(noAliasConfig(), false).crossesStatements() &&
             cse::LoopTargetLocalizePass(noAliasConfig(), false).preservesEffects(),
         "");
  const std::string conservativeDirect = runPass(scalarSrc, noAliasConfig());
  expect("conservative direct construction leaves loops unchanged",
         !has(runPass(scalarSrc, cse::CSEConfig{}), "_acc_"),
         conservativeDirect);
  const std::string safeOut = runPipeline(callSrc, cse::CSEConfig{});
  expect("noAlias=false pipeline leaves the loop untouched",
         !has(safeOut, "_acc_"), safeOut);
  const std::string noAliasOut = runPipeline(callSrc, noAliasConfig());
  expect("noAlias=true pipeline wires the pass",
         has(noAliasOut, "_acc_"), noAliasOut);

  // Unsupported/alias declaration spellings must not become private locals.
  const std::string aliasArrSrc =
      "double f(Arr& a, int n) {"
      " for (int i = 0; i < n; ++i) { a[0] += 1.0; } return a[0]; }";
  {
    cse::CSEConfig cfg = noAliasConfig();
    cfg.typeAliases["Arr"] = "double[4]";
    expect("array alias target is rejected",
           !has(runPass(aliasArrSrc, cfg), "_acc_"), "");
  }
  const std::string aliasRefSrc =
      "double f(Ref x, int n) {"
      " for (int i = 0; i < n; ++i) { x = x + 1.0; } return x; }";
  {
    cse::CSEConfig cfg = noAliasConfig();
    cfg.typeAliases["Ref"] = "double&";
    expect("reference alias target is resolved or rejected safely",
           !has(runPass(aliasRefSrc, cfg), "Ref _acc_"), "");
  }
  const std::string aliasVecSrc =
      "double f(Vec& u, int n) {"
      " for (int i = 0; i < n; ++i) { u[0] += 1.0; } return u[0]; }";
  {
    cse::CSEConfig cfg = vectorConfig();
    cfg.typeAliases["Vec"] = "Vector<double, 2>";
    const std::string out = runPass(aliasVecSrc, cfg);
    expect("vector alias lane uses scalar element type",
           has(out, "double _acc_u_0 = u[0];") &&
               !has(out, "Vec _acc_"), out);
  }
  const std::string classRefSrc =
      "double f(Foo& x, int n) {"
      " for (int i = 0; i < n; ++i) { x = x + 1.0; } return x; }";
  expect("unknown class reference target is rejected",
         !has(runPass(classRefSrc, noAliasConfig()), "_acc_"), "");

  // A huge non-integral index must not overflow the long long cast in the
  // pass; build the IR directly so the builder cannot reject it first.
  {
    cse::CSEConfig cfg = vectorConfig();
    cse::IRModule mod;
    mod.funcSig.params.push_back(
        {"Vector<double, 2>&", "u", cse::AliasClass::Reference});
    mod.getVar("u");
    auto loop = std::make_unique<cse::ForLoopIR>();
    auto stmt = std::make_unique<cse::AssignIR>();
    stmt->targetExpr = mod.createArrayAccess(
        mod.getVar("u"), mod.createConst(1e300), false);
    stmt->compoundOp = cse::OpCode::Add;
    stmt->value = mod.createConst(1.0);
    auto body = std::make_unique<cse::BlockIR>();
    body->stmts.push_back(std::move(stmt));
    loop->body = std::move(body);
    auto block = std::make_unique<cse::BlockIR>();
    block->stmts.push_back(std::move(loop));
    mod.body = std::move(block);
    const std::string before = cse::dumpModule(mod);
    cse::LoopTargetLocalizePass pass(cfg, /*crossAliasable=*/false);
    pass.run(mod);
    expect("out-of-range vector index is rejected without UB",
           cse::dumpModule(mod) == before, cse::dumpModule(mod));
  }

  // A cross-lane read in a vector update is rejected.
  const std::string crossLaneSrc =
      "double f(Vector<double, 2>& u, double x, int n) {"
      " for (int i = 0; i < n; ++i) { u[0] += u[1]; }"
      " return u[0] + u[1];"
      "}";
  const std::string crossLaneOut = runPass(crossLaneSrc, vectorConfig());
  expect("cross-lane target read is rejected",
         !has(crossLaneOut, "_acc_"), crossLaneOut);

  // A loop-control statement or an impure call blocks the loop.
  const std::string breakSrc =
      "double f(double& acc, int n) {"
      " for (int i = 0; i < n; ++i) { acc += 1.0; break; }"
      " return acc;"
      "}";
  const std::string breakOut = runPass(breakSrc, noAliasConfig());
  expect("loop control blocks localization", !has(breakOut, "_acc_"),
         breakOut);

  const std::string impureSrc =
      "double f(double& acc, int n) {"
      " for (int i = 0; i < n; ++i) { acc += unknown(acc); }"
      " return acc;"
      "}";
  const std::string impureOut = runPass(impureSrc, noAliasConfig());
  expect("impure call blocks localization", !has(impureOut, "_acc_"),
         impureOut);

  // ReadMaterialize: hoist read-only array loads before an aliasable store.
  const std::string readSrc =
      "double f(const double* a, double* out) {"
      " out[0] = 1.0;"
      " double x = a[0];"
      " out[1] = 2.0;"
      " double y = a[1];"
      " return x + y + out[0] + out[1];"
      "}";
  const std::string readOut = runReadPass(readSrc, noAliasConfig(), true);
  const size_t load0 = readOut.find("_load_");
  const size_t store0 = readOut.find("out[0] = 1.0;");
  expect("read-only array loads materialize before aliasable stores",
         load0 != std::string::npos && store0 != std::string::npos &&
             load0 < store0 && readOut.find("a[0]") < store0 &&
             readOut.find("a[1]") < store0 &&
             readOut.find("a[0]") != std::string::npos &&
             readOut.find("a[1]") != std::string::npos,
         readOut);
  expect("read materialization declares contract",
         cse::ReadMaterializePass(noAliasConfig(), false).crossesStatements() &&
             cse::ReadMaterializePass(noAliasConfig(), false).preservesEffects(),
         "");
  expect("conservative read-materialize pass is a no-op",
         !has(runReadPass(readSrc, cse::CSEConfig{}), "_load_"), "");
  expect("noAlias pipeline wires ReadMaterialize",
         has(runPipeline(readSrc, noAliasConfig()), "_load_"), "");

  const std::string sameRootSrc =
      "double f(double* a, double* out) {"
      " out[0] = 1.0;"
      " a[0] = 2.0;"
      " double x = a[1];"
      " out[1] = x;"
      " return x;"
      "}";
  expect("write to the load's own root blocks materialization",
         !has(runReadPass(sameRootSrc, noAliasConfig()), "_load_"), "");

  const std::string localPtrWriteSrc =
      "double f(const double* a, double* p, double* out) {"
      " double* q = p;"
      " out[0] = 1.0;"
      " q[0] = 2.0;"
      " double x = a[0];"
      " out[1] = x;"
      " return x;"
      "}";
  expect("non-parameter alias write blocks materialization",
         !has(runReadPass(localPtrWriteSrc, noAliasConfig()), "_load_"), "");

  const std::string branchBoundarySrc =
      "double f(const double* a, double* out, int k) {"
      " out[0] = 1.0;"
      " if (k) { out[1] = 2.0; }"
      " double x = a[0];"
      " out[2] = x;"
      " return x;"
      "}";
  expect("control-flow boundary stops materialization",
         !has(runReadPass(branchBoundarySrc, noAliasConfig()), "_load_"), "");

  const std::string guardedTernarySrc =
      "double f(const double* a, double* out, int k) {"
      " out[0] = 1.0;"
      " double x = k ? a[0] : 0.0;"
      " return x + out[0];"
      "}";
  expect("guarded ternary load is not hoisted",
         !has(runReadPass(guardedTernarySrc, noAliasConfig()), "_load_"), "");

  const std::string guardedLogicalSrc =
      "double f(const double* a, double* out, int k) {"
      " out[0] = 1.0;"
      " int r = k && (a[0] > 0.0);"
      " return r + out[0];"
      "}";
  expect("guarded logical RHS load is not hoisted",
         !has(runReadPass(guardedLogicalSrc, noAliasConfig()), "_load_"), "");

  const std::string reusedAcrossStoreSrc =
      "double f(const double* a, double* out) {"
      " double x = a[0];"
      " out[0] = 1.0;"
      " double y = a[0];"
      " return x + y + out[0];"
      "}";
  const std::string reusedOut =
      runReadPass(reusedAcrossStoreSrc, noAliasConfig());
  expect("load reused after a store is materialized once",
         has(reusedOut, "_load_") &&
             reusedOut.find("_load_") < reusedOut.find("out[0] = 1.0;"),
         reusedOut);

  const std::string declaredIndexSrc =
      "double f(const double* a, double* out) {"
      " out[0] = 1.0;"
      " int i = 0;"
      " double x = a[i];"
      " return x;"
      "}";
  expect("load reading a run-local declaration is left alone",
         !has(runReadPass(declaredIndexSrc, noAliasConfig()), "_load_"), "");

  if (failures != 0) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("ALL LOOP-PROMOTION CHECKS PASSED\n");
  return 0;
}
