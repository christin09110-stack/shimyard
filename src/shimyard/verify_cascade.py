"""Knock-on rule: fold errors that follow from a missing header into that header's cause.

Rule (committed before set 4 was chosen; used for set 4 and, labelled "re-scored", for sets 1-3):

An error E is a knock-on of missing header H when all of these hold:
  1. E is a compile error whose message is `implicit declaration of function 'X'` or
     `unknown type name 'X'`, and E is not already a cascade, a header error, or credited to a
     project-wide setting or library;
  2. a project file P other than E's own file declares X: for a function, `X` followed by `(` on a
     line that is not a call inside a function body is not checked; we accept any line in P with
     `\\bX\\s*\\(` (functions) or `\\bX\\b` (types) outside comments that start the line;
  3. qcc reported, in P itself, either "H: No such file or directory" or an error already marked
     as a cascade of H (e.g. `unknown type name '__u8'` after linux/types.h failed), and E's unit
     reaches P: that error was reported in E's unit, or its include chain (`via`) lists E's file or
     E's unit. verify keeps each error once, in the first unit that hit it, hence the `via` test.
     The first such error in P, by line, names H.
  (v1 of this rule, commit 985a5f7, required the error in P to be in E's own unit; on the frozen
  sets that folded 7 errors and missed i2c-tools' 24 calls, because verify reports smbus.h's
  errors only for the first unit. v2 is the rule used for set 4.)
E then joins the cause "header: H". Nothing else changes: per-error and line-level recall still
count E on its own, and E is credited only if a finding points at it or at H.

Why: when a project header cannot be parsed because a header it includes is missing, its
prototypes fail and every call becomes an implicit declaration. Fixing H (or shimming it) removes
them all; counting each call as a separate missed cause understates recall. The rule needs the
project tree (to find P) and the frozen errors; it does not recompile.
"""
from __future__ import annotations

import re
from pathlib import Path

KNOCK_ON = re.compile(r"implicit declaration of function '(\w+)'|unknown type name '(\w+)'")
_SKIP_SUFFIX = {".c", ".cc", ".cpp", ".cxx"}   # declarations live in headers


def _declares(text: str, name: str, is_type: bool) -> bool:
    rx = re.compile(rf"\b{re.escape(name)}\b" if is_type else rf"\b{re.escape(name)}\s*\(")
    return any(rx.search(ln) and not ln.lstrip().startswith(("//", "*", "/*")) for ln in text.splitlines())


def _broken_headers(items: list) -> dict:
    """{path: (H, files that reach it)} for each project header with a missing-header error or a
    cascade; the files are the units the errors were reported in plus their include chains."""
    out: dict = {}
    for d in sorted(items, key=lambda d: (d.path, d.line)):
        h = d.symbol if d.kind == "header" else (d.cascade_of if d.cascade_of not in ("", "?") else "")
        if h and Path(d.path).suffix not in _SKIP_SUFFIX:
            first, reach = out.setdefault(d.path, (h, set()))
            reach.add(d.unit)
            reach.update(v[0] for v in d.via)
    return out


def fold_cascades(items: list, root: str | Path) -> int:
    """Set d.folded_into = H on every knock-on error; return how many were folded."""
    root = Path(root)
    broken = _broken_headers(items)
    texts: dict = {}
    n = 0
    for d in items:
        d.folded_into = ""
        if d.kind != "compile" or d.cascade_of or getattr(d, "cleared", False):
            continue
        if any(how in ("setting", "library") for how in getattr(d, "credit", {}).values()):
            continue
        m = KNOCK_ON.search(d.message)
        if not m:
            continue
        name, is_type = (m.group(1), False) if m.group(1) else (m.group(2), True)
        for path, (h, reach) in broken.items():
            if path == d.path or not ({d.unit, d.path} & reach):
                continue
            if path not in texts:
                try:
                    texts[path] = (root / path).read_text(errors="replace")
                except OSError:
                    texts[path] = ""
            if _declares(texts[path], name, is_type):
                d.folded_into, n = h, n + 1
                break
    return n
