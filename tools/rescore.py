"""Re-score frozen `shimyard verify` runs with the cause-level scorer, without re-running the scan.

    .venv/bin/python tools/rescore.py results/verify-set-2/run1 results/verify-set-2/rescored

What is kept from the frozen JSON: the findings (the scan is not run again, so no rule change can
leak in) and the list of QNX-only compiler errors. What is new:
  - each failing C unit is configured and compiled again with qcc exactly as verify does, once as
    before and once with -D_QNX_SOURCE; the frozen errors that disappear are marked "cleared"
    (the reproduction rate, frozen errors seen again in the plain recompile, is printed per project);
  - PS227 is credited only with cleared errors; recall is reported per root cause (the headline),
    per error, and strictly at line level (verify_score).
Statuses of findings no error matches stay as frozen ("not confirmed" vs "not compiled").
Configure arguments are the ones recorded in eval/verify-set.md and eval/verify-set-2.md.
"""
from __future__ import annotations

import json
import sys
import tempfile
from pathlib import Path

from shimyard.model import load_rules
from shimyard.sdk import find_sdk
from shimyard.verify_build import compile_units
from shimyard.verify_compile import Diag
from shimyard.verify_probe import cleared_by_define, mark
from shimyard.verify_score import cause_of, judge, summarize

CONFIGURE_ARGS = {   # as recorded before the frozen runs
    "libevdev": ["-Dtests=disabled", "-Ddocumentation=disabled"], "rtl_433": ["-DENABLE_RTLSDR=OFF"],
    "iputils": ["-DBUILD_MANS=false", "-DSKIP_TESTS=true"], "libmpdclient": ["-Ddocumentation=false"],
    "paho.mqtt.c": ["-DPAHO_ENABLE_TESTING=OFF"], "nanomsg": ["-DNN_TESTS=OFF", "-DNN_ENABLE_DOC=OFF"],
}
FIELDS = ("path", "line", "kind", "symbol", "message", "libs", "unit", "via", "cascade_of")


def _args(project: str) -> list[str]:
    return next((v for k, v in CONFIGURE_ARGS.items() if project.startswith(k)), [])


def rescore(doc: dict, sdk, rules: dict) -> dict:
    root = Path(doc["root"].replace("~", str(Path.home()), 1))
    items = [Diag(severity="error", **{k: e[k] for k in FIELDS}) for e in doc["compiler_errors"]]
    for d in items:
        d.via = [tuple(v) for v in d.via]
    failing = {u["source"] for u in doc["units"] if u["qcc_errors"]}
    probe, reproduced = {}, None
    if failing and doc["summary"].get("scored", True):
        with tempfile.TemporaryDirectory(prefix="shimyard-rescore-") as work:
            units, *_ = compile_units(root, sdk, Path(work), _args(doc["project"]), [])
            probe = cleared_by_define(units, failing, sdk, root)
        seen = set().union(*(p.get("before_keys", set()) for p in probe.values())) if probe else set()
        frozen = [d for d in items if d.kind == "compile" and d.unit in probe]
        reproduced = (sum(d.key() in seen for d in frozen), len(frozen))
    n_cleared = mark(items, probe)
    findings = doc["findings"]
    compiled = {f["path"] for f in findings if f["status"] in ("confirmed", "not confirmed")}
    compiled |= {u["source"] for u in doc["units"]}
    judge(findings, items, rules, compiled, compiled)
    fs = doc["summary"]
    s = {"units": fs["units"], "qcc_ok": fs["qcc_ok"], "host_ok": fs["host_ok"],
         **summarize(findings, items, fs["units"], fs["host_ok"])}
    s["define_probe"] = {"define": "_QNX_SOURCE", "units_recompiled": len(probe), "errors_cleared": n_cleared,
                         "frozen_errors_reproduced": reproduced}
    out = {k: v for k, v in doc.items() if k not in ("summary", "compiler_errors", "findings")}
    out["rescored"] = "cause-level scorer on the frozen findings and errors; scan not re-run"
    out["frozen_summary"] = doc["summary"]
    out["summary"] = s
    out["compiler_errors"] = [{**{k: getattr(d, k) for k in FIELDS}, "found_by": sorted(set(d.found_by)),
                               "credit": dict(sorted(d.credit.items())), "cleared_by_qnx_source": d.cleared,
                               "cause": cause_of(d)} for d in items]
    out["findings"] = findings
    return out


def main(src: str, dst: str) -> None:
    sdk = find_sdk()
    if sdk is None:
        sys.exit("QNX SDP 8.0 not found: the -D_QNX_SOURCE probe needs qcc")
    rules = {r.id: r for r in load_rules()}
    Path(dst).mkdir(parents=True, exist_ok=True)
    for p in sorted(Path(src).glob("verify-*.json")):
        if p.name.endswith("-scan.json"):
            continue
        doc = rescore(json.loads(p.read_text()), sdk, rules)
        (Path(dst) / p.name).write_text(json.dumps(doc, indent=1, default=list) + "\n")
        s = doc["summary"]
        print(f"{doc['project']}: causes {s['causes_found']}/{s['causes']}, per error {s['found']}/"
              f"{s['qnx_only_errors']}, line {s['line_found']}/{s['qnx_only_errors']}, probe {s['define_probe']}",
              flush=True)


if __name__ == "__main__":
    main(*sys.argv[1:3])
