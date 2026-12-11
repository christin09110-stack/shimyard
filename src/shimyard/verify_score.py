"""Score scan findings against what qcc really reported (`shimyard verify`).

Finding status:
  confirmed       a QNX-only compiler/link/configure error is tied to it (see matches())
  not confirmed   its file was compiled for QNX and nothing ties an error to it
  not compiled    no compiled unit includes its file; for link rules, its file built no object
  runtime         the rule's claim is about run time (SocketCAN needs an io-sock module,
                  sysconf returns -1 ...): the code compiles, so a compiler cannot judge it
  not checkable   build-file, path, real-time-readiness and platform-list rules, and notes
Findings the scan marks "likely optional" (inside HAVE_/WITH_/USE_ tests, Linux backend files)
are judged the same way but scored in their own bucket, never in the headline.

Matching (strict, used for every published number): same file and
  - the same symbol (or the symbol appears in qcc's message), or
  - the same line, or
  - the finding is the exact `#include` line through which qcc reached the failing header.
For link rules: the library the rule names, or the same file and symbol.
The old rule also accepted any error within 2 lines; it is still computed ("proximity") so the
effect of dropping it is visible, but it is not used for statuses or the headline.

Recall, three ways, the first is the headline:
  cause recall   errors collapsed into root causes (verify_score.cause_of): one per project-wide
                 setting, one per missing library, a missing header with its cascades, else one per
                 error; a cause is found when any of its errors is
  per error      any credit, including project-wide (setting) and library-wide (link) credit
  line level     only errors a finding points at: same symbol, same line, or the #include line
PS227 (strict ISO mode) is credited only with errors that recompiling the unit with -D_QNX_SOURCE
really removes (verify_probe), not with every implicit declaration in the project.

Precision headline: precision per (rule, file) group, over compile-checkable, non-optional findings,
because that is how the report presents them (one row per rule and file), and one project that
writes `struct sockaddr_can` 270 times should not decide the number. Per-finding precision is
reported next to it.
"""
from __future__ import annotations

import re

UNCHECKABLE = {"filesystem-layout", "rt-readiness", "build-system", "platform-guard"}
LINE_SLACK = 2
MIN_BASELINE = 0.8   # host gcc must compile at least this share of units, or nothing is scored


def checkable(rule) -> bool:
    m = rule.match or {}
    if m.get("project_link") or m.get("oslist") == "error" or rule.verify_errors or rule.verify_define:
        return True       # link rules; an #error qcc compiled past was not reached
    return rule.severity != "note" and rule.category not in UNCHECKABLE and not rule.runtime


def credit(f, d, link_lib: str | None, proximity: bool = False, project_rx=None, define: bool = False) -> str | None:
    """How finding f explains error d: "line" (same symbol, same line, or the #include that leads
    to it), "library" (a link error needing the library a link rule names, anywhere in the project),
    "setting" (a build-setting rule: its define was tested and clears d, or its error regex matches),
    or None."""
    if define:
        return "setting" if getattr(d, "cleared", False) else None
    if project_rx is not None:
        return "setting" if project_rx.search(d.message) else None
    if d.kind.startswith("link"):
        if f["path"] == d.path and f["symbol"] == d.symbol:
            return "line"
        if link_lib and any(lib.startswith(f"lib{link_lib}.") for lib in d.libs):
            return "library"
        return None
    sym = f["symbol"].strip("<>\"")
    if f["path"] == d.path:
        if sym and (sym == d.symbol or (len(sym) > 3 and sym in d.message)):
            return "line"
        if f["line"] == d.line or (proximity and abs(f["line"] - d.line) <= LINE_SLACK):
            return "line"
    slack = LINE_SLACK if proximity else 0
    return "line" if any(f["path"] == p and abs(f["line"] - ln) <= slack for p, ln in d.via) else None


def matches(f, d, link_lib: str | None, proximity: bool = False, project_rx=None, define: bool = False) -> bool:
    return credit(f, d, link_lib, proximity, project_rx, define) is not None


def judge(findings: list[dict], items: list, rules: dict, compiled: set[str], linked: set[str],
          proximity: bool = False) -> None:
    for d in items:
        d.found_by, d.credit = [], {}
    for f in findings:
        r = rules[f["rule"]]
        f.pop("compiler", None)
        if r.runtime:
            f["status"] = "runtime"
            continue
        lib = ((r.match or {}).get("project_link") or {}).get("library")
        prx = re.compile(r.verify_errors) if r.verify_errors and not r.verify_define else None
        hits = []
        for d in items:
            how = credit(f, d, lib, proximity, prx, bool(r.verify_define))
            if how:
                hits.append(d)
                if d.credit.get(f["rule"]) != "line":
                    d.credit[f["rule"]] = how
        for d in hits:
            d.found_by.append(f["rule"])
        if hits:
            f["status"], f["compiler"] = "confirmed", hits[0].message
        elif not checkable(r):
            f["status"] = "not checkable"
        elif f["path"] in (linked if lib else compiled) or ((prx is not None or r.verify_define) and compiled):
            f["status"] = "not confirmed"
        else:
            f["status"] = "not compiled"


def cause_of(d) -> str:
    """The root cause an error belongs to. Project-wide causes count once: every error that
    -D_QNX_SOURCE clears is one cause (strict ISO feature-test macros), every error a build-setting
    rule's regex explains is one cause per rule, every link error needing the same library is one
    cause, a missing header and the errors that follow from it are one cause. Everything else is
    its own cause."""
    if getattr(d, "cleared", False):
        return "setting: strict ISO feature-test macros (-D_QNX_SOURCE clears these)"
    settings = sorted(r for r, how in getattr(d, "credit", {}).items() if how == "setting")
    if settings:
        return f"setting: {settings[0]}"
    if d.kind == "link-needs-lib" and d.libs:
        return f"library: {d.libs[0].split('.')[0]}"
    if d.kind == "header":
        return f"header: {d.symbol}"
    if d.cascade_of and d.cascade_of != "?":
        return f"header: {d.cascade_of}"
    if getattr(d, "folded_into", ""):
        return f"header: {d.folded_into}"   # knock-on rule, verify_cascade
    return f"error: {d.path}:{d.symbol or d.line}"


def causes(items: list) -> dict:
    out: dict = {}
    for d in items:
        out.setdefault(cause_of(d), []).append(d)
    return out


def _ratio(a: int, b: int):
    return round(a / b, 3) if b else None


def precision_parts(findings: list[dict]) -> dict:
    """Counts for headline (non-optional) and the likely-optional bucket, per finding and per group."""
    out = {}
    for bucket, keep in (("main", lambda f: not f["feature_guarded"]), ("optional", lambda f: f["feature_guarded"])):
        fs = [f for f in findings if keep(f) and f["status"] in ("confirmed", "not confirmed")]
        conf = sum(f["status"] == "confirmed" for f in fs)
        groups: dict = {}
        for f in fs:
            groups[(f["rule"], f["path"])] = groups.get((f["rule"], f["path"]), False) or f["status"] == "confirmed"
        out[bucket] = {"judged": len(fs), "confirmed": conf, "precision": _ratio(conf, len(fs)),
                       "groups": len(groups), "groups_confirmed": sum(groups.values()),
                       "group_precision": _ratio(sum(groups.values()), len(groups))}
    return out


def summarize(findings: list[dict], items: list, units: int, host_ok: int,
              proximity_view: dict | None = None) -> dict:
    count = {s: sum(1 for f in findings if f["status"] == s)
             for s in ("confirmed", "not confirmed", "not compiled", "not checkable", "runtime")}
    parts = precision_parts(findings)
    found = sum(1 for d in items if d.found_by)
    line_found = sum(1 for d in items if "line" in getattr(d, "credit", {}).values())
    roots = [d for d in items if not d.cascade]
    rfound = sum(1 for d in roots if d.found_by)
    cs = causes(items)
    cfound = sum(1 for ds in cs.values() if any(d.found_by for d in ds))
    baseline = _ratio(host_ok, units) or 0.0
    s = {"findings": len(findings), **count,
         "headline": "group_precision (per rule+file, strict matching, likely-optional findings excluded)",
         "group_precision": parts["main"]["group_precision"],
         "groups_confirmed": parts["main"]["groups_confirmed"], "groups_judged": parts["main"]["groups"],
         "precision": parts["main"]["precision"], "judged": parts["main"]["judged"],
         "confirmed_main": parts["main"]["confirmed"], "optional": parts["optional"],
         "recall_headline": "cause_recall (each project-wide cause counted once)",
         "causes": len(cs), "causes_found": cfound, "cause_recall": _ratio(cfound, len(cs)),
         "qnx_only_errors": len(items), "found": found, "missed": len(items) - found,
         "recall": _ratio(found, len(items)),
         "line_found": line_found, "line_recall": _ratio(line_found, len(items)),
         "root_errors": len(roots), "root_found": rfound, "root_recall": _ratio(rfound, len(roots)),
         "host_baseline": baseline, "scored": baseline >= MIN_BASELINE and units > 0}
    if not s["scored"]:
        s["warning"] = (f"host gcc compiled only {host_ok} of {units} units ({baseline:.0%}); below "
                        f"{MIN_BASELINE:.0%} the comparison says more about the guessed build than about "
                        "QNX, so no precision or recall is given")
    if proximity_view:
        s["with_proximity"] = proximity_view
    return s
