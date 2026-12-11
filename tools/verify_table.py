"""Markdown table of `shimyard verify` JSON results, one row per project plus pooled rows.

    python tools/verify_table.py results/verify-set-2/rescored/verify-*.json

Recall three ways (verify_score): per root cause (the headline), per error (any credit), and
strictly at line level. Pooled numbers add up counts over the scored projects only (host
baseline >= 80%). A second pooled row leaves out "driver" errors: in set 2 these are lldpd's 61
"compilation terminated" lines, a verify artefact fixed after that run.
"""
import json
import sys


def pct(n, d):
    return f"{100 * n / d:.1f}% ({n}/{d})" if d else "n/a (0/0)"


def counts(doc, drop_driver=False):
    errs = [e for e in doc["compiler_errors"] if not (drop_driver and e["kind"] == "driver")]
    causes = {}
    for e in errs:
        causes[e["cause"]] = causes.get(e["cause"], False) or bool(e["found_by"])
    s = doc["summary"]
    return dict(e=len(errs), f=sum(bool(e["found_by"]) for e in errs),
                lf=sum("line" in e.get("credit", {}).values() for e in errs),
                c=len(causes), cf=sum(causes.values()),
                gj=s["groups_judged"], gc=s["groups_confirmed"])


def row(doc):
    s = doc["summary"]
    name = doc["project"] + (f" `{doc['commit'][:7]}`" if doc.get("commit") else "")
    units = f"{s['units']} ({s['qcc_ok']} / {s['host_ok']})"
    if not s.get("scored", True):
        why = f"not scored: host gcc compiled {s['host_ok']}/{s['units']}"
        return f"| {name} | {units} | {s['qnx_only_errors']} | {why} | | | |", None
    c = counts(doc)
    cells = [name, units, str(c["e"]), pct(c["cf"], c["c"]), pct(c["f"], c["e"]), pct(c["lf"], c["e"]),
             pct(c["gc"], c["gj"])]
    return "| " + " | ".join(cells) + " |", doc


def pooled(docs, label, drop_driver=False):
    t = dict(e=0, f=0, lf=0, c=0, cf=0, gj=0, gc=0)
    for d in docs:
        for k, v in counts(d, drop_driver).items():
            t[k] += v
    return (f"| **{label}** | | {t['e']} | {pct(t['cf'], t['c'])} | {pct(t['f'], t['e'])} | "
            f"{pct(t['lf'], t['e'])} | {pct(t['gc'], t['gj'])} |")


def main(paths):
    print("| Project | Units (qcc ok / host ok) | QNX-only errors | **Recall per root cause** | Recall per error"
          " | Recall, line level only | Precision per rule+file |")
    print("|---|---|---|---|---|---|---|")
    docs = []
    for p in paths:
        line, d = row(json.load(open(p)))
        print(line)
        if d:
            docs.append(d)
    print(pooled(docs, "Pooled (scored projects)"))
    if any(e["kind"] == "driver" for d in docs for e in d["compiler_errors"]):
        print(pooled(docs, "Pooled, without the verify-artefact driver errors", drop_driver=True))


if __name__ == "__main__":
    main(sys.argv[1:])
