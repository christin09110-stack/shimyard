"""Test a build-setting finding by changing the setting: recompile with a define, see what clears.

PS227 says "in strict ISO mode QNX's headers hide POSIX/BSD/XSI names; add -D_QNX_SOURCE". The old
scorer credited it with every QNX-only error whose message looked like a hidden name (any implicit
declaration anywhere), whatever the cause. This module turns that into evidence: each unit qcc
failed on is compiled again with the define added, and exactly the errors that disappear are the
ones the setting explains. They form one root cause per project ("feature-test macros").

Used by `shimyard verify` and by tools/rescore.py (re-scoring frozen runs: same units, same
compiler, the frozen error list is matched by (path, symbol or line, kind)).
"""
from __future__ import annotations

from pathlib import Path

from .sdk import TARGETS, VERIFY_ARCH
from .verify_compile import Diag, _compile, qcc_flag, strip_includes

DEFINE = "_QNX_SOURCE"


def _qcc_errors(unit, sdk, root: Path, extra: list[str]) -> list[Diag]:
    """The unit's qcc errors exactly as run_unit computes them, plus the extra flags."""
    variant = TARGETS[VERIFY_ARCH] + ("_cxx" if unit.lang == "c++" else "")
    implicit = ["-Werror=implicit-function-declaration"] if unit.lang == "c" else []
    qflags = [qcc_flag(f, unit.lang) for f in strip_includes(unit.flags, lambda d: d == str(sdk.include))]
    qunit = type(unit)(source=unit.source, cwd=unit.cwd, lang=unit.lang, flags=qflags + extra)
    _, errors, _ = _compile([sdk.qcc, f"-V{variant}"], "-Wc,-idirafter,{}", qunit, root, sdk.env,
                            ["-fsyntax-only", "-fdiagnostics-plain-output", *implicit])
    return errors


def key(path: str, symbol: str, line: int, kind: str) -> tuple:
    return (path, symbol or line, kind)


def cleared_by_define(units: list, failing: set[str], sdk, root: Path, define: str = DEFINE) -> dict:
    """{unit source (rel): {"before": n, "after": n, "cleared": set of error keys}} for each failing
    C unit. C++ units are skipped: g++ defines _GNU_SOURCE-like extensions already and the setting
    PS227 names is a C dialect one."""
    from .verify_compile import _in_root
    out = {}
    for u in units:
        rel = _in_root(str(u.source), u.cwd, root) or str(u.source)
        if rel not in failing or u.lang != "c":
            continue
        before = {e.key() for e in _qcc_errors(u, sdk, root, [])}
        after = {e.key() for e in _qcc_errors(u, sdk, root, [f"-D{define}"])}
        out[rel] = {"before": len(before), "after": len(after), "cleared": before - after, "before_keys": before}
    return out


def mark(items: list, probe: dict) -> int:
    """Set d.cleared on each compile error the define removed (in any unit that reported it)."""
    cleared = set().union(*(p["cleared"] for p in probe.values())) if probe else set()
    n = 0
    for d in items:
        d.cleared = d.kind == "compile" and d.key() in cleared
        n += d.cleared
    return n
