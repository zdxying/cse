#include <cstdio>
#include <string>

#include "config/cse_config.h"
#include "driver/file.h"

namespace {

int failures = 0;

// A region is optimized (not skipped) and no cross-write extraction happened:
// the two reads must stay separate, and no `_cse_` temporary may appear.
void expectConservative(const char* name, const std::string& source,
                        const char* repeated) {
  cse::driver::FileOptions options;
  options.optimize.config = cse::CSEConfig{};
  options.inputPath = "alias_scan.cpp";
  cse::driver::FileResult result = cse::driver::optimizeFile(source, options);

  const size_t first = result.output.find(repeated);
  const size_t second =
      first == std::string::npos
          ? std::string::npos
          : result.output.find(repeated, first + 1);
  const bool ok = result.exitCode == 0 && result.optimizedRegions == 1 &&
                  result.output.find("_cse_") == std::string::npos &&
                  first != std::string::npos && second != std::string::npos;
  if (!ok) ++failures;
  std::printf("%-56s %s\n", name, ok ? "OK" : "FAIL");
  if (!ok) {
    std::printf("      exit=%d optimized=%zu shared=%s\n", result.exitCode,
                result.optimizedRegions,
                result.output.find("_cse_") == std::string::npos ? "no" : "yes");
  }
}

// A by-value alias must still be shareable: this is the control that the scan
// did not simply turn everything into Unknown.
void expectShared(const char* name, const std::string& source) {
  cse::driver::FileOptions options;
  options.optimize.config = cse::CSEConfig{};
  options.inputPath = "alias_scan.cpp";
  cse::driver::FileResult result = cse::driver::optimizeFile(source, options);
  const bool ok = result.exitCode == 0 && result.optimizedRegions == 1 &&
                  result.output.find("_cse_") != std::string::npos;
  if (!ok) ++failures;
  std::printf("%-56s %s\n", name, ok ? "OK" : "FAIL");
}

const char* kBody = R"(
double f(TYPE r, const double& y) {
  double a = y * 2.0;
  r = 5.0;
  double b = y * 2.0;
  return a + b;
}
)";

std::string withType(const std::string& decls, const std::string& type) {
  std::string body = kBody;
  body.replace(body.find("TYPE"), 4, type);
  return decls + "//@cse\n" + body;
}

}  // namespace

int main() {
  expectConservative(
      "namespace alias conflict (reference first)",
      withType("namespace A { using Same = double&; }\n"
               "namespace B { using Same = double; }\n",
               "A::Same"),
      "y + y");

  expectConservative(
      "namespace alias conflict (struct first)",
      withType("namespace A { struct Same { double v; }; }\n"
               "namespace B { using Same = double&; }\n",
               "B::Same"),
      "y + y");

  expectConservative(
      "global struct then alias conflicts",
      withType("struct Clash { double v; };\nusing Clash = double&;\n",
               "Clash"),
      "y + y");

  expectConservative(
      "global alias then struct conflicts",
      withType("using Clash = double&;\nstruct Clash { double v; };\n",
               "Clash"),
      "y + y");

  expectConservative("bare T is a reference alias",
                     withType("using T = double&;\n", "T"), "y + y");

  expectConservative("case-sensitive alias name",
                     withType("using Float = double&;\n", "Float"), "y + y");

  expectConservative(
      "typedef array",
      "typedef double Arr[8];\n//@cse\n"
      "double f(Arr a, double& y) {\n"
      "  double p = a[0] * 2.0;\n"
      "  y = 5.0;\n"
      "  double q = a[0] * 2.0;\n"
      "  return p + q;\n"
      "}\n",
      "a[0]");

  expectConservative(
      "function-local using is not a file fact",
      withType("void helper() { using Local = double&; }\n", "Local"),
      "y + y");

  expectConservative(
      "#if 0 alias is not a fact",
      withType("#if 0\nusing Hidden = double&;\n#endif\n", "Hidden"), "y + y");

  expectConservative(
      "template alias is unresolved",
      withType("template <class Q> using R = Q&;\n", "R<double>"), "y + y");

  expectShared("by-value alias still shares",
               withType("using Value = double;\n", "Value"));

  if (failures == 0) std::printf("ALL ALIAS-SCAN CHECKS PASSED\n");
  return failures == 0 ? 0 : 1;
}
