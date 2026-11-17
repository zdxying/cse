#!/usr/bin/env python3
"""Source-level module layering check.

Walks src/ and plugins/ and parses every `#include "..."`. Each include is
resolved to a repo-relative path (a leading `./` / `../` is relative to the
including file; otherwise the `-Isrc` root and the including file's directory
are tried) and classified into one of the source layers. The check then pins
the allowed dependency edges, so a layering violation fails here instead of
silently re-coupling the modules.

The boundary is enforced without exceptions. `src/model/` is a neutral leaf
vocabulary (the emit model) that every other layer may include; no layer may
include across the remaining boundaries unless the edge is listed below.

The only exemption is the `src/ir/ir_builder.h` compatibility shim including
../lower/ir_builder.h; the shim itself is not analysed (the implementation
lives in lower/).

Exit 0 iff no violation exists.
"""

import glob
import os
import re
import sys

ROOT = sys.argv[1] if len(sys.argv) > 1 else "."
ROOT = os.path.abspath(ROOT)

INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"')

# Layer name -> repo-relative prefix. Order matters only for lookup.
LAYERS = {
    "config": "src/config/",
    "model": "src/model/",
    "frontend": "src/frontend/",
    "ir": "src/ir/",
    "lower": "src/lower/",
    "analysis": "src/analysis/",
    "passes": "src/passes/",
    "backend": "src/backend/",
    "driver": "src/driver/",
    "plugins": "plugins/",
    # Last: only the root umbrella header matches this prefix. The specific
    # layer prefixes above win because lookup is in insertion order.
    "sdk": "src/",
}

# Allowed project-header edges. Every layer may include itself.
ALLOWED = {
    "config": set(),
    "model": set(),  # a neutral leaf: no project includes at all
    "frontend": {"config", "model", "frontend"},
    "ir": {"config", "model", "ir"},
    "lower": {"config", "model", "frontend", "ir", "lower"},
    "analysis": {"config", "model", "ir", "analysis"},
    "passes": {"config", "model", "ir", "analysis", "passes"},
    "backend": {"config", "model", "ir", "backend"},
    "driver": {
        "config", "model", "frontend", "ir", "lower", "analysis", "passes",
        "backend",
    },
    "plugins": set(LAYERS),  # a plugin may include anything
    "sdk": {  # the umbrella header may expose every core layer
        "config", "model", "frontend", "ir", "lower", "analysis", "passes",
        "backend", "driver",
    },
}

# Empty: the layering boundary has no debt edges left. The value would be the
# reason printed on every run.
ALLOWLIST = {}

# Files that exist only to forward to their new home and are therefore not
# classified themselves.
SHIMS = {
    os.path.join("src", "ir", "ir_builder.h"): "../lower/ir_builder.h",
}


def rel(path):
    return os.path.relpath(os.path.abspath(path), ROOT).replace(os.sep, "/")


def classify(repo_path):
    for layer, prefix in LAYERS.items():
        if repo_path.startswith(prefix):
            return layer
    return None


def resolve(includer, inc):
    """Resolve a quoted include to a repo-relative path, or None."""
    if inc.startswith("./") or inc.startswith("../"):
        cand = os.path.normpath(os.path.join(os.path.dirname(includer), inc))
        return cand.replace(os.sep, "/")
    # `-Isrc` root first (the build's include root), then the file's directory.
    for cand in (os.path.join("src", inc),
                 os.path.join(os.path.dirname(includer), inc)):
        cand = os.path.normpath(cand).replace(os.sep, "/")
        if os.path.exists(os.path.join(ROOT, cand)):
            return cand
    return None


def main():
    files = sorted(
        glob.glob(os.path.join(ROOT, "src", "**", "*.h"), recursive=True)
        + glob.glob(os.path.join(ROOT, "src", "**", "*.cpp"), recursive=True)
        + glob.glob(os.path.join(ROOT, "plugins", "**", "*.h"), recursive=True)
        + glob.glob(os.path.join(ROOT, "plugins", "**", "*.cpp"), recursive=True)
    )

    checked = 0
    includes = 0
    allowlisted = []
    violations = []

    for path in files:
        repo = rel(path)
        if repo in SHIMS:
            continue
        from_layer = classify(repo)
        if from_layer is None:
            continue
        checked += 1
        with open(path, encoding="utf-8") as fh:
            lines = fh.readlines()
        for lineno, line in enumerate(lines, 1):
            m = INCLUDE_RE.match(line)
            if not m:
                continue
            inc = m.group(1)
            target = resolve(repo, inc)
            if target is None:
                continue
            to_layer = classify(target)
            if to_layer is None:
                continue
            includes += 1
            if to_layer == from_layer:
                continue
            if target.startswith("plugins/") and repo.startswith("src/"):
                violations.append(
                    f"{repo}:{lineno}: src/ may not include plugins/: {inc}")
                continue
            if to_layer in ALLOWED[from_layer]:
                continue
            reason = ALLOWLIST.get((from_layer, to_layer))
            if reason is not None:
                allowlisted.append(
                    f"ALLOW {repo}:{lineno}: {from_layer} -> {to_layer} "
                    f"({inc}) -- {reason}")
                continue
            violations.append(
                f"{repo}:{lineno}: {from_layer} -> {to_layer} is not allowed "
                f"({inc})")

    for entry in allowlisted:
        print(entry)
    for v in violations:
        print(f"FAIL  {v}")
    if violations:
        sys.exit(1)
    print(f"checked {checked} files, {includes} project includes; "
          f"{len(allowlisted)} allowlisted edge(s) remaining")


if __name__ == "__main__":
    main()
