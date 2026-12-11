"""`shimyard verify`: compile the project with qcc for QNX 8.0 and check the scan against it.

Steps: configure the build for QNX (verify_build: CMake, Meson, autotools, else per file),
compile each unit with qcc and with the host gcc (verify_compile), keep what only QNX rejects,
then scan the project *configured*: each compiled file is scanned with the macros qcc really
defined for it (`qcc -E -dM`, which includes the build's -D flags and generated config.h), so
code the QNX build never compiles (`#ifdef HAVE_EPOLL` when configure found no epoll) is not
reported. Findings are scored by verify_score (statuses, strict matching, headline).
Errors inside files the scanner skips on purpose (bundled copies of Linux kernel headers) are
moved to the project line that includes them, or dropped when there is none.
"""
from __future__ import annotations

import json
import shutil
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from .config import parse_dm
from .ppeval import Config
from .scanner import scan
from .sdk import TARGETS, VERIFY_ARCH, library_exports
from .verify_build import compile_units
from .verify_compile import (Diag, dependency_pkg, host_exports, link_items, qnx_only, run_unit,
                             split_dependencies, symbol_of)
from .verify_probe import cleared_by_define, mark
from .verify_report import to_html, to_text  # noqa: F401  (re-exported for the CLI)
from .verify_cascade import fold_cascades
from .verify_score import cause_of, checkable, judge, matches, summarize  # noqa: F401


def _git_rev(root: Path) -> str:
    """The project's own commit; '' for a release tarball that happens to sit inside another repo."""
    r = subprocess.run(["git", "-C", str(root), "rev-parse", "--show-toplevel", "--short", "HEAD"],
                       capture_output=True, text=True)
    lines = r.stdout.split()
    return lines[1] if r.returncode == 0 and len(lines) == 2 and Path(lines[0]).resolve() == root else ""


def file_configs(results) -> dict[str, Config]:
    """rel path -> macros qcc defined there. A header seen from several units gets the union:
    a macro counts as defined if any unit that includes the header defines it."""
    out: dict[str, Config] = {}
    for r in results:
        if not r.macros:
            continue
        dm = parse_dm(r.macros)
        for p in [r.source, *r.deps]:
            c = out.setdefault(p, Config(complete=True))
            for k, v in dm.items():
                c.defined.setdefault(k, v)
    return out


def _relocate_skipped(items: list, skipped: set[str]) -> list:
    out = []
    for d in items:
        if d.path not in skipped:
            out.append(d)
            continue
        via = [v for v in d.via if v[0] not in skipped]
        if via:
            d.path, d.line = via[0]
            out.append(d)
    return out


def verify(root: str | Path, sdk, rules: list, *, jobs: int = 8, configure_args: list[str] | None = None,
           workdir: str | None = None, progress=None) -> dict:
    root = Path(root).resolve()
    say = progress or (lambda *_: None)
    work = Path(workdir) if workdir else Path(tempfile.mkdtemp(prefix="shimyard-verify-"))
    work.mkdir(parents=True, exist_ok=True)
    log: list[str] = []
    units, how, cfg_errors, linked, cfg_info = compile_units(root, sdk, work, configure_args or [], log)
    say(f"{len(units)} compile units ({how})")
    objdir = work / "obj"
    objdir.mkdir(exist_ok=True)
    host_cc = {"c": shutil.which("gcc") or "cc", "c++": shutil.which("g++") or "c++"}
    with ThreadPoolExecutor(jobs) as ex:
        hu = cfg_info.pop("host_units", {})
        results = list(ex.map(lambda u: run_unit(u, sdk, root, objdir, host_cc, hu.get(u.source)), units))
    say(f"qcc compiled {sum(r.qcc_ok for r in results)}/{len(results)}; "
        f"host gcc {sum(r.host_ok for r in results)}/{len(results)}")
    items = [Diag(path=c["path"], line=c["line"], severity="error", message=c["message"],
                  symbol=symbol_of(c["message"]), kind="configure", unit=c["path"]) for c in cfg_errors]
    items += qnx_only(results) + link_items(results, sdk, root, library_exports(sdk), host_exports())
    items, dependencies = split_dependencies(items)
    # a library the QNX build already links (mosquitto: `if(QNX) ... socket`) is not missing
    items = [d for d in items if not (d.kind == "link-needs-lib" and
                                      any(lib.split(".")[0][3:] in linked for lib in d.libs))]
    # test the strict-ISO setting: recompile each failing C unit with -D_QNX_SOURCE (verify_probe)
    probe = cleared_by_define(units, {r.source for r in results if r.qcc_errors}, sdk, root)
    n_cleared = mark(items, probe)
    plain = scan(root, rules)
    configs = file_configs(results)
    res = scan(root, rules, file_configs=configs)
    skipped = {p for p, _ in res.skipped}
    n_items = len(items)
    items = _relocate_skipped(items, skipped)
    by_id = {r.id: r for r in rules}
    findings = [f.to_dict() for f in res.findings]
    compiled = {r.source for r in results} | {d for r in results for d in r.deps}
    linked_objs = {r.source for r in results if r.obj}
    # the same findings with the old +-2 line rule, only to show what dropping it changes
    prox = [dict(f) for f in findings]
    judge(prox, items, by_id, compiled, linked_objs, proximity=True)
    prox_view = {"recall": round(sum(1 for d in items if d.found_by) / len(items), 3) if items else None,
                 "confirmed": sum(f["status"] == "confirmed" for f in prox)}
    # the unconfigured scan, judged the same way, to show what the configured scan removed
    pf = [f.to_dict() for f in plain.findings]
    judge(pf, items, by_id, compiled, linked_objs)
    judge(findings, items, by_id, compiled, linked_objs)   # last: found_by is the strict view
    n_folded = fold_cascades(items, root)                   # knock-on rule (verify_cascade)
    if not workdir:
        shutil.rmtree(work, ignore_errors=True)
    host_ok = sum(r.host_ok for r in results)
    summary = {"units": len(results), "qcc_ok": sum(r.qcc_ok for r in results), "host_ok": host_ok,
               **summarize(findings, items, len(results), host_ok, prox_view)}
    summary["configured_scan"] = {
        "files_with_qcc_macros": len(configs), "findings_unconfigured": len(pf), "findings_configured": len(findings),
        "unconfigured_not_confirmed": sum(f["status"] == "not confirmed" for f in pf),
        "configured_not_confirmed": summary["not confirmed"]}
    summary["errors_in_skipped_files_dropped"] = n_items - len(items)
    summary["knock_on_folded"] = n_folded
    summary["define_probe"] = {"define": "_QNX_SOURCE", "units_recompiled": len(probe), "errors_cleared": n_cleared}
    return {
        "tool": "shimyard verify", "project": root.name, "root": str(root).replace(str(Path.home()), "~"),
        "commit": _git_rev(root), "qcc": sdk.version(), "target": f"{VERIFY_ARCH} ({TARGETS[VERIFY_ARCH]})",
        "host_compiler": subprocess.run([host_cc["c"], "-dumpfullversion"], capture_output=True,
                                        text=True).stdout.strip(),
        "units_from": how, "configure": {k: v for k, v in cfg_info.items() if v},
        "configure_log": [ln.replace(str(Path.home()), "~") for ln in log[-40:]], "build_links": sorted(linked),
        "units": [{"source": r.source, "qcc_ok": r.qcc_ok, "host_ok": r.host_ok, "host_baseline": r.host_baseline,
                   "qcc_errors": len(r.qcc_errors)} for r in results],
        "summary": summary,
        "compiler_errors": [{"path": d.path, "line": d.line, "kind": d.kind, "symbol": d.symbol,
                             "message": d.message, "libs": d.libs, "unit": d.unit, "via": d.via,
                             "cascade_of": d.cascade_of, "cleared_by_qnx_source": d.cleared,
                             "credit": dict(sorted(d.credit.items())), "cause": cause_of(d), "folded_into": d.folded_into,
                             "found_by": sorted(set(d.found_by))} for d in items],
        "missing_dependencies": sorted({f"{d.symbol} ({dependency_pkg(d.symbol)} on the host)"
                                        for d in dependencies}),
        "findings": findings,
        "_scan": res,   # the configured ScanResult, for the linked scan report (not written to JSON)
    }


def write(doc: dict, out_json: str | None, out_html: str | None, rules: list | None = None) -> None:
    """JSON, verify HTML, and next to the HTML a scan report of the configured scan, linked from it."""
    res = doc.pop("_scan", None)
    if out_json:
        Path(out_json).write_text(json.dumps(doc, indent=1) + "\n")
    if out_html:
        href = None
        if res is not None and rules:
            from .output import to_html as scan_html
            from .scanner import effort
            sp = Path(out_html).with_name(Path(out_html).stem + "-scan.html")
            sp.write_text(scan_html(res, rules, effort(res.findings, rules)))
            href = sp.name
        Path(out_html).write_text(to_html(doc, href))
