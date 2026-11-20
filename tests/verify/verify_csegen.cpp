// Contract checks for the `csegen` generator's fail-fast behaviour and coverage
// accounting.
//
// Every check drives the same entry point `bin/csegen` uses
// (`cse::freelb::generateUrHeader`), so the CLI's exit code follows from the
// return value without re-testing argument parsing. The defects pinned here all
// made a failed or empty run look successful:
//
//   - an unknown `--lattice` name matched nothing and wrote a header with zero
//     specializations, exit 0;
//   - a marked region holding a namespace (or any unmodeled top-level
//     construct) was dropped and the empty header still written;
//   - a run that emitted nothing was written as if it had succeeded;
//   - the reported specialization count was `structs x lattice sets`, which
//     undercounts force.h (its TLatSetD struct emits one specialization per
//     spatial component).
//
// Usage: v_csegen <tests/csegen/force.h> <scratch-dir>
// Build (one command, wrapped here for the 90-column limit):
//   g++ -std=c++17 -O2 -Isrc -Iplugins/freelb tests/verify/verify_csegen.cpp
//       bin/libcse_freelb.a bin/libcse.a -o v_csegen
#include <sys/stat.h>

#include <cstdio>
#include <exception>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "ur_emit.h"

namespace {

int failures = 0;

void expect(const char* what, bool ok, const std::string& detail = "") {
  if (!ok) ++failures;
  std::printf("%-58s %s\n", what, ok ? "OK" : "FAIL");
  if (!ok && !detail.empty()) std::printf("      %s\n", detail.c_str());
}

bool fileExists(const std::string& path) {
  std::ifstream f(path);
  return f.good();
}

std::string readFile(const std::string& path) {
  std::ifstream f(path);
  std::ostringstream s;
  s << f.rdbuf();
  return s.str();
}

void writeFile(const std::string& path, const std::string& text) {
  std::ofstream f(path);
  f << text;
}

// Run the generator with stdout/stderr captured, so one case's diagnostics do
// not bury the verifier's own output and the message text can be asserted.
struct Run {
  bool ok = false;
  std::string err;
  std::string out;
};

Run runGenerator(const std::string& input, const std::string& output,
                 const cse::freelb::UrGenerateOptions& opts,
                 cse::freelb::UrCoverage* coverage = nullptr) {
  std::ostringstream outBuf, errBuf;
  std::streambuf* oldOut = std::cout.rdbuf(outBuf.rdbuf());
  std::streambuf* oldErr = std::cerr.rdbuf(errBuf.rdbuf());
  Run r;
  try {
    r.ok = cse::freelb::generateUrHeader(input, output, opts, coverage);
  } catch (const std::exception& e) {
    r.err = std::string("exception: ") + e.what();
  }
  std::cout.rdbuf(oldOut);
  std::cerr.rdbuf(oldErr);
  r.err += errBuf.str();
  r.out = outBuf.str();
  return r;
}

bool contains(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

// Specialization definitions in a generated header. Every one is emitted as a
// line starting with `struct <Name><...>{` at column 0.
int countSpecializations(const std::string& text) {
  int n = 0;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t eol = text.find('\n', pos);
    if (eol == std::string::npos) eol = text.size();
    if (text.compare(pos, 7, "struct ") == 0) ++n;
    pos = eol + 1;
  }
  return n;
}

// A failing run must report and must not write the output file.
void expectRefusal(const char* what, const Run& r, const std::string& output,
                   const std::string& wanted, const char* reason) {
  const bool refused = !r.ok && !fileExists(output) && contains(r.err, wanted);
  std::string detail;
  if (r.ok) detail = "the run reported success";
  else if (fileExists(output)) detail = "wrote " + output;
  else if (!contains(r.err, wanted))
    detail = "missing diagnostic '" + wanted + "'; got: " + r.err;
  expect(what, refused, detail + " (" + reason + ")");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: %s <tests/csegen/force.h> <scratch-dir>\n",
                 argv[0]);
    return 2;
  }
  const std::string fixture = argv[1];
  const std::string dir = argv[2];
  // The cases need basenames `moment.h` / `equilibrium.h` / `force.h` (that is
  // how the generator picks the include and namespace), so they get a scratch
  // directory of their own rather than the harness's shared work dir.
  ::mkdir(dir.c_str(), 0777);

  // 1. The valid force shape: 3 structs, 6 lattice sets, and 28 specializations
  //    (ForcePopImpl and ForceLoopInitImpl: 1 per set; ScalarForcePopImpl: d per
  //    set). The count is taken from the output text, not from the summary, so
  //    a summary that drifts from the file fails here.
  {
    const std::string output = dir + "/csegen_force.ur.h";
    std::remove(output.c_str());
    cse::freelb::UrCoverage cov;
    Run r = runGenerator(fixture, output, {}, &cov);
    const std::string text = readFile(output);
    const int written = countSpecializations(text);
    std::string detail = "coverage.specializations=" +
                         std::to_string(cov.specializations) +
                         " structs=" + std::to_string(cov.structs) +
                         " text=" + std::to_string(written);
    expect("force.h emits 28 specializations", r.ok && written == 28, detail);
    expect("coverage matches the emitted text",
           cov.specializations == written && cov.structs == 3 &&
               cov.skippedStructs == 0 && cov.regions == 3,
           detail);
    expect("coverage is reported in the summary",
           contains(r.err, "28 specializations") &&
               contains(r.err, "3 structs") && contains(r.out, "28 specializations"),
           r.err + r.out);
    expect("per-component specializations are present",
           contains(text, "ScalarForcePopImpl<T, D3Q19<T>, 2>{") &&
               contains(text, "ForcePopImpl<T, D2Q9<T>>{") &&
               !contains(text, "ScalarForcePopImpl<T, D2Q9<T>, 2>{"),
           "expected force specializations missing");
    std::remove(output.c_str());
  }

  // 2. A lattice subset must count only what it emits: D2Q9 + D3Q19 give
  //    ForcePopImpl x2 + ScalarForcePopImpl (2 + 3 components) + one per
  //    ForceLoopInitImpl = 9.
  {
    const std::string output = dir + "/csegen_force_subset.ur.h";
    std::remove(output.c_str());
    cse::freelb::UrGenerateOptions opts;
    opts.lattices = {"D2Q9", "D3Q19"};
    cse::freelb::UrCoverage cov;
    Run r = runGenerator(fixture, output, opts, &cov);
    const int written = countSpecializations(readFile(output));
    expect("a lattice subset counts its own specializations",
           r.ok && written == 9 && cov.specializations == 9,
           "written=" + std::to_string(written) +
               " coverage=" + std::to_string(cov.specializations));
    std::remove(output.c_str());
  }

  // 3. An unknown lattice name is an error, not an empty header.
  {
    const std::string output = dir + "/csegen_unknown.ur.h";
    std::remove(output.c_str());
    cse::freelb::UrGenerateOptions opts;
    opts.lattices = {"D2Q9X"};
    Run r = runGenerator(fixture, output, opts);
    expectRefusal("unknown --lattice fails and writes no file", r, output,
                  "unknown lattice set 'D2Q9X'", "typo must not look like success");
    expect("the unknown-lattice diagnostic lists the supported sets",
           contains(r.err, "D2Q9") && contains(r.err, "D3Q27"), r.err);
  }

  // 4. A marked region holding a namespace cannot be regenerated: its structs
  //    never reach `parsed.structDefs`, which used to yield an empty header.
  {
    const std::string input = dir + "/moment.h";
    const std::string output = dir + "/csegen_ns.ur.h";
    writeFile(input,
              "// @cse\n"
              "namespace moment {\n"
              "template <typename T, typename LatSet>\n"
              "struct Foo {\n"
              "  __any__ static inline T f(T x) { return x + x; }\n"
              "};\n"
              "}\n");
    std::remove(output.c_str());
    Run r = runGenerator(input, output, {});
    expectRefusal("a namespace region fails and writes no file", r, output,
                  "namespace 'moment' inside a //@cse region",
                  "region-local namespaces are not regenerated");
    expect("the namespace diagnostic names the expected fix",
           contains(r.err, "mark each struct"), r.err);
    std::remove(input.c_str());
  }

  // 5. A marked region with an unmodeled top-level construct is refused for the
  //    same reason the region driver passes it through: regeneration would drop
  //    the construct. `int value = 3;` is such a construct.
  {
    const std::string input = dir + "/force.h";
    const std::string output = dir + "/csegen_unmodeled.ur.h";
    writeFile(input, "// @cse\nint value = 3;\n");
    std::remove(output.c_str());
    Run r = runGenerator(input, output, {});
    expectRefusal("an unmodeled top-level construct fails, no file", r, output,
                  "unmodeled top-level construct", "silent drop is wrong");
    std::remove(input.c_str());
  }

  // 5b. A marked region holding only a using declaration is regenerated from
  //     the AST too; silently dropping it would leave the header missing a name
  //     its specializations may use.
  {
    const std::string input = dir + "/moment.h";
    const std::string output = dir + "/csegen_using.ur.h";
    writeFile(input, "// @cse\nusing MyT = double;\n");
    std::remove(output.c_str());
    Run r = runGenerator(input, output, {});
    expectRefusal("a using-only region fails and writes no file", r, output,
                  "using declaration inside a //@cse region",
                  "a dropped alias is not success");
    std::remove(input.c_str());
  }

  // 6. Regions that parse but contain no struct at all (a free function) emit
  //    zero specializations; that is an error, not an empty success.
  {
    const std::string input = dir + "/equilibrium.h";
    const std::string output = dir + "/csegen_func.ur.h";
    writeFile(input,
              "// @cse\n"
              "double helper(double a, double b) { return a + b; }\n");
    std::remove(output.c_str());
    cse::freelb::UrCoverage cov;
    Run r = runGenerator(input, output, {}, &cov);
    expectRefusal("zero specializations fails and writes no file", r, output,
                  "no specializations emitted", "empty output is not success");
    expect("the zero-specialization diagnostic counts the ignored function",
           contains(r.err, "1 free function(s) ignored"), r.err);
    std::remove(input.c_str());
  }

  if (failures != 0) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("ALL CSEGEN CHECKS PASSED\n");
  return 0;
}
