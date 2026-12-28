#!/usr/bin/env python3
"""Public SDK surface check.

The installed headers are the source-level SDK. This check keeps the line
between the public surface and the internal headers explicit:

  * every header under src/ is classified as PUBLIC or INTERNAL (a new header
    cannot silently join the SDK);
  * every public header compiles standalone with only -Isrc;
  * a public header may only include public headers -- no internal pass header,
    no compatibility shim, no plugins/ or tests/ include;
  * the umbrella src/cse.h includes every public header and nothing else.

Internal headers stay installed for transitional use, but they are not covered
by this contract.

Exit 0 iff every check passes.
"""

import glob
import os
import re
import shlex
import subprocess
import sys

ROOT = sys.argv[1] if len(sys.argv) > 1 else "."
ROOT = os.path.abspath(ROOT)
SRC = os.path.join(ROOT, "src")

INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"')

PUBLIC = {
    "cse.h",
    "analysis/cost_model.h",
    "analysis/effects.h",
    "analysis/expansion.h",
    "analysis/purity.h",
    "backend/codegen.h",
    "config/cse_config.h",
    "driver/file.h",
    "driver/optimize.h",
    "frontend/ast.h",
    "frontend/ast_emit.h",
    "frontend/diagnostics.h",
    "frontend/lexer.h",
    "frontend/parser.h",
    "frontend/region_extractor.h",
    "frontend/token.h",
    "ir/alias_class.h",
    "ir/dag_node.h",
    "ir/ir_module.h",
    "ir/ir_utils.h",
    "ir/location.h",
    "ir/opcode.h",
    "ir/statement.h",
    "ir/stmt_walk.h",
    "lower/ir_builder.h",
    "model/emit_model.h",
    "passes/pass.h",
    "passes/pass_manager.h",
    "passes/pipeline.h",
}

INTERNAL = {
    # Compatibility shims: retained for old include paths, not a stable surface.
    "frontend/cse_config.h",
    "ir/ir_builder.h",
    # Debug dump format, not an API.
    "ir/ir_printer.h",
    # Concrete pipeline passes: compose through PipelineBuilder instead.
    "passes/algebraic_simplify.h",
    "passes/cleanup.h",
    "passes/constant_fold.h",
    "passes/cse_pass.h",
    "passes/dce.h",
    "passes/expr_recomb.h",
    "passes/licm.h",
    "passes/loop_target_localize.h",
    "passes/loop_unroll.h",
    "passes/read_materialize.h",
    "passes/reassociate.h",
    "passes/value_prop.h",
}

UMBRELLA = "cse.h"


def rel(path):
    return os.path.relpath(os.path.abspath(path), SRC).replace(os.sep, "/")


def resolve(header, inc):
    """Resolve a quoted include to a src-relative path, or None."""
    candidates = []
    if inc.startswith("./") or inc.startswith("../"):
        candidates.append(os.path.join(os.path.dirname(header), inc))
    else:
        # `-Isrc` root first, then the including header's directory.
        candidates.append(inc)
        candidates.append(os.path.join(os.path.dirname(header), inc))
    for cand in candidates:
        cand = os.path.normpath(cand).replace(os.sep, "/")
        if os.path.exists(os.path.join(SRC, cand)):
            return cand
    return None


def includes_of(header):
    with open(os.path.join(SRC, header), encoding="utf-8") as fh:
        return [
            (lineno, INCLUDE_RE.match(line).group(1))
            for lineno, line in enumerate(fh, 1)
            if INCLUDE_RE.match(line)
        ]


def main():
    failures = []
    all_headers = {
        rel(path)
        for path in glob.glob(os.path.join(SRC, "**", "*.h"), recursive=True)
    }

    for header in sorted((PUBLIC | INTERNAL) - all_headers):
        failures.append(f"classified header does not exist: src/{header}")
    for header in sorted(all_headers - PUBLIC - INTERNAL):
        failures.append(
            f"unclassified header: src/{header} (add it to PUBLIC or INTERNAL)")
    for header in sorted(PUBLIC & INTERNAL):
        failures.append(f"header is both PUBLIC and INTERNAL: src/{header}")

    public_includes = 0
    umbrella_seen = set()
    for header in sorted(PUBLIC):
        for lineno, inc in includes_of(header):
            target = resolve(header, inc)
            if target is None:
                failures.append(
                    f"src/{header}:{lineno}: unresolved quoted include {inc!r}")
                continue
            public_includes += 1
            if header == UMBRELLA:
                umbrella_seen.add(target)
            if target not in PUBLIC:
                kind = "internal" if target in INTERNAL else "unclassified"
                failures.append(
                    f"src/{header}:{lineno}: public header includes {kind} "
                    f"header src/{target}")

    for header in sorted(PUBLIC - {UMBRELLA}):
        if header not in umbrella_seen:
            failures.append(f"src/{UMBRELLA} does not include public header {header}")

    cxx = shlex.split(os.environ.get("CXX", "g++"))
    for header in sorted(PUBLIC):
        path = os.path.join(SRC, header)
        proc = subprocess.run(
            cxx + ["-std=c++17", f"-I{SRC}", "-fsyntax-only", "-x", "c++", path],
            capture_output=True,
            text=True,
        )
        if proc.returncode != 0:
            first = (proc.stderr.strip().splitlines() or ["unknown error"])[0]
            failures.append(f"src/{header} does not compile standalone: {first}")

    if failures:
        for failure in failures:
            print(f"FAIL  {failure}")
        sys.exit(1)

    print(f"checked {len(PUBLIC)} public headers ({public_includes} includes), "
          f"{len(INTERNAL)} internal; public surface OK")


if __name__ == "__main__":
    main()
