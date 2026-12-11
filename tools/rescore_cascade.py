"""Apply the knock-on rule (verify_cascade) to frozen verify JSON; nothing is re-run.

    .venv/bin/python tools/rescore_cascade.py <frozen dir> <out dir>

Kept from the frozen JSON: findings, compiler errors, their credits and found_by (so recall per
error and line level do not move). Only the cause of each error is recomputed, with the
knock-on rule committed in src/shimyard/verify_cascade.py. Output JSON carries
"rescored_cascade" with the scorer commit.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

from shimyard.verify_cascade import fold_cascades
from shimyard.verify_compile import Diag
from shimyard.verify_score import cause_of

FIELDS = ("path", "line", "kind", "symbol", "message", "libs", "unit", "via", "cascade_of")


def main(src: str, dst: str) -> None:
    rev = subprocess.run(["git", "log", "-1", "--format=%h", "--", "src/shimyard/verify_cascade.py"],
                         capture_output=True, text=True).stdout.strip()
    Path(dst).mkdir(parents=True, exist_ok=True)
    for p in sorted(Path(src).glob("verify-*.json")):
        if p.name.endswith("-scan.json"):
            continue
        doc = json.loads(p.read_text())
        errs = doc["compiler_errors"]
        if errs and "cause" not in errs[0]:
            continue
        root = doc["root"].replace("~", os.path.expanduser("~"), 1)
        items = []
        for e in errs:
            d = Diag(severity="error", **{k: e[k] for k in FIELDS})
            d.cleared, d.credit, d.found_by = e.get("cleared_by_qnx_source", False), e.get("credit", {}), e["found_by"]
            items.append(d)
        n = fold_cascades(items, root)
        before = {}
        for e in errs:
            before[e["cause"]] = before.get(e["cause"], False) or bool(e["found_by"])
        for e, d in zip(errs, items):
            e["cause_before_cascade_rule"], e["cause"], e["folded_into"] = e["cause"], cause_of(d), d.folded_into
        after = {}
        for e in errs:
            after[e["cause"]] = after.get(e["cause"], False) or bool(e["found_by"])
        s = doc["summary"]
        s["causes_before_cascade_rule"] = {"causes": s.get("causes"), "causes_found": s.get("causes_found")}
        if s.get("causes") is not None:
            s["causes"], s["causes_found"] = len(after), sum(after.values())
            s["cause_recall"] = round(s["causes_found"] / s["causes"], 3) if s["causes"] else None
        s["knock_on_folded"] = n
        doc["rescored_cascade"] = f"re-scored with cascade rule committed at {rev}; frozen findings and errors"
        (Path(dst) / p.name).write_text(json.dumps(doc, indent=1) + "\n")
        print(f"{doc['project']}: causes {sum(before.values())}/{len(before)} -> {s['causes_found']}/{s['causes']}"
              f" ({n} knock-on errors folded)", flush=True)


if __name__ == "__main__":
    main(*sys.argv[1:3])
