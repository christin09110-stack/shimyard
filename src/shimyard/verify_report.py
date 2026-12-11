"""Text and HTML for `shimyard verify`, in the scan report's paper-and-ink style.

Compiler errors are grouped by root cause: a header qcc could not find comes first, with the
errors that follow from it (cascades) nested under it.
"""
from __future__ import annotations

import html
from collections import defaultdict


def _pct(v) -> str:
    return "n/a" if v is None else f"{v * 100:.1f}%"


def _groups(errors: list[dict]) -> list[tuple[dict | None, list[dict]]]:
    """[(first error of a root cause, the rest)]: one group per cause (verify_score.cause_of), so the
    21 errors -D_QNX_SOURCE clears are one row with 20 under it, a missing header carries its
    cascades. Older JSON without causes: missing headers with their cascades, else one per error."""
    if errors and "cause" in errors[0]:
        by: dict = {}
        for d in sorted(errors, key=lambda d: (d["kind"] != "header", d["path"], d["line"])):
            by.setdefault(d["cause"], []).append(d)
        return [(ds[0], ds[1:]) for _, ds in sorted(by.items(), key=lambda kv: (-len(kv[1]), kv[0]))]
    by_hdr = defaultdict(list)
    roots = []
    for d in errors:
        if d["cascade_of"] and d["cascade_of"] != "?":
            by_hdr[(d["unit"], d["cascade_of"])].append(d)
        else:
            roots.append(d)
    out = []
    for d in sorted(roots, key=lambda d: (d["path"], d["line"])):
        kids = by_hdr.pop((d["unit"], d["symbol"]), []) if d["kind"] == "header" else []
        out.append((d, kids))
    for (_, hdr), kids in sorted(by_hdr.items()):
        out.append((None, kids))
    return out


def headline_lines(s: dict) -> list[str]:
    if not s.get("scored", True):
        return [f"WARNING: {s['warning']}."]
    o = s["optional"]
    out = []
    if "cause_recall" in s:
        out.append(f"recall per root cause {_pct(s['cause_recall'])} ({s['causes_found']} of {s['causes']} causes)"
                   "  <- headline: project-wide causes counted once")
        out.append(f"  per error {_pct(s['recall'])} ({s['found']} of {s['qnx_only_errors']}); line level only "
                   f"{_pct(s['line_recall'])} ({s['line_found']} of {s['qnx_only_errors']}: a finding at the "
                   "symbol, line or #include)")
        dp = s.get("define_probe")
        if dp:
            out.append(f"  -D_QNX_SOURCE probe: {dp['units_recompiled']} failing units recompiled, "
                       f"{dp['errors_cleared']} errors cleared (only those count for PS227)")
    else:
        out.append(f"recall {_pct(s['recall'])} ({s['found']} of {s['qnx_only_errors']} QNX-only errors)")
    out += [f"precision {_pct(s['group_precision'])} per rule+file ({s['groups_confirmed']} of {s['groups_judged']} "
            f"groups, strict matching, likely-optional findings excluded)",
            f"  per finding {_pct(s['precision'])} ({s['confirmed_main']} of {s['judged']}); likely-optional bucket: "
            f"{o['confirmed']} of {o['judged']} confirmed"]
    p = s.get("with_proximity")
    if p:
        out.append(f"  the old +-2 line matching would give recall {_pct(p['recall'])} and "
                   f"{p['confirmed']} confirmed findings (strict: {s['confirmed']})")
    return out


def to_text(doc: dict) -> str:
    s = doc["summary"]
    cfg = doc.get("configure", {})
    out = [f"shimyard verify: {doc['project']} {doc['commit']}  (qcc {doc['qcc']}, host gcc {doc['host_compiler']})",
           f"units: {s['units']} from {doc['units_from']}; qcc compiled {s['qcc_ok']}, host gcc {s['host_ok']}"]
    for e in cfg.get("host_too", []):
        out.append(f"configure: {e['path']}:{e['line']} {e['message'][:90]}  [fails on the host too: not a QNX error]")
    if cfg.get("note"):
        out.append(f"configure: {cfg['note']}")
    out += headline_lines(s)
    out.append(f"findings: {s['findings']}  confirmed {s['confirmed']}  not confirmed {s['not confirmed']}  "
               f"not compiled {s['not compiled']}  runtime (not checkable by compiling) {s['runtime']}  "
               f"not checkable {s['not checkable']}")
    c = s.get("configured_scan")
    if c:
        out.append(f"configured scan (qcc's own macros for {c['files_with_qcc_macros']} files): "
                   f"{c['findings_unconfigured']} -> {c['findings_configured']} findings; not confirmed "
                   f"{c['unconfigured_not_confirmed']} -> {c['configured_not_confirmed']}")
    groups = _groups(doc["compiler_errors"])
    for n, (root, kids) in enumerate(groups):
        if n >= 30:
            out.append(f"  ... {len(groups) - n} more causes in the JSON/HTML report")
            break
        allc = ([root] if root else []) + kids
        found = sorted({r for d in allc for r in d["found_by"]})
        tag = ("found by " + ",".join(found)) if found else "MISSED"
        head = allc[0]
        if "cause" in head:
            out.append(f"  {head['cause']}  ({len(allc)} error{'s' if len(allc) > 1 else ''})  [{tag}]")
        for d in allc[:3]:
            out.append(f"      {d['path']}:{d['line']}  {d['message'][:100]}")
        if len(allc) > 3:
            out.append(f"      ... {len(allc) - 3} more of this cause")
    return "\n".join(out)


CSS = """:root{--paper:#f5f1e8;--ink:#1d1b16;--rule:#cfc6b4;--mute:#6b6355;--ok:#2d6a3e;--bad:#b3261e;--note:#3d5a80;
--mono:ui-monospace,Menlo,Consolas,monospace}
@media (prefers-color-scheme:dark){:root{--paper:#191712;--ink:#ece6d8;--rule:#3a352b;--mute:#a59d8c;--ok:#86c99a;--bad:#f0907a;--note:#9cb6d8}}
body{background:var(--paper);color:var(--ink);font:15px/1.5 Charter,"Bitstream Charter",Georgia,serif;margin:0}
main{max-width:1080px;margin:0 auto;padding:40px 16px 80px}
h1{font:600 28px/1.2 var(--mono);margin:0 0 6px} h2{font-size:19px;margin:34px 0 8px}
.sub{color:var(--mute);font:13px var(--mono);margin:0 0 22px}
.stats{display:flex;flex-wrap:wrap;gap:30px;border-top:2px solid var(--ink);border-bottom:1px solid var(--rule);padding:16px 0}
.stats b{display:block;font:600 32px/1 var(--mono)} .stats span{font-size:13px;color:var(--mute)}
.warn{border-left:4px solid var(--bad);padding:8px 14px;margin:16px 0}
.cap{font-size:13px;color:var(--mute);max-width:90ch}
table{border-collapse:collapse;width:100%;font-size:13px} th{text-align:left;font:600 11px var(--mono);color:var(--mute);
border-bottom:1px solid var(--rule);padding:3px 8px 3px 0} td{padding:3px 10px 3px 0;border-top:1px dotted var(--rule);vertical-align:top}
td.w,td.k{font-family:var(--mono);white-space:nowrap} tr.casc td:first-child{padding-left:22px;color:var(--mute)}
tr.cause td{font-weight:600;border-top:1px solid var(--rule);padding-top:8px}
.f{color:var(--ok)} .m{color:var(--bad)} .wrap{overflow-x:auto} a{color:var(--note)}"""


def to_html(doc: dict, scan_href: str | None = None) -> str:
    s, e = doc["summary"], html.escape
    rows = []
    for root, kids in _groups(doc["compiler_errors"]):
        allc = ([root] if root else []) + kids
        if "cause" in allc[0]:
            found = ", ".join(sorted({r for d in allc for r in d["found_by"]}))
            rows.append(f"<tr class=cause><td colspan=3>{e(allc[0]['cause'])} · {len(allc)} error"
                        f"{'s' if len(allc) > 1 else ''}</td><td class='{'f' if found else 'm'}'>{e(found or 'missed')}</td></tr>")
        for d, cls in ([(root, "casc" if "cause" in allc[0] else "")] if root else []) + [(k, "casc") for k in kids]:
            fb = ", ".join(d["found_by"])
            rows.append(f"<tr class='{cls}'><td class=w>{e(d['path'])}:{d['line']}</td><td class=k>{e(d['kind'])}</td>"
                        f"<td>{e(d['message'])}</td><td class='{'f' if fb else 'm'}'>{e(fb or 'missed')}</td></tr>")
    frows = "".join(
        f"<tr><td class=k>{e(f['rule'])}</td><td class=w>{e(f['path'])}:{f['line']}</td><td>{e(f['symbol'])}</td>"
        f"<td class=k>{e(f['status'])}{' · optional' if f['feature_guarded'] else ''}</td><td>{e(f.get('compiler', ''))}</td></tr>"
        for f in sorted(doc["findings"], key=lambda f: (f["status"], f["path"], f["line"])))
    if s.get("scored", True):
        cr = s.get("cause_recall", s["recall"])
        stats = (f"<div><b>{_pct(cr)}</b><span>recall per root cause ({s.get('causes_found', s['found'])} of "
                 f"{s.get('causes', s['qnx_only_errors'])}), the headline</span></div>"
                 f"<div><b>{_pct(s['recall'])}</b><span>per error ({s['found']} of {s['qnx_only_errors']})</span></div>"
                 f"<div><b>{_pct(s.get('line_recall'))}</b><span>line level only ({s.get('line_found', '-')} of "
                 f"{s['qnx_only_errors']})</span></div>"
                 f"<div><b>{s['groups_confirmed']} of {s['groups_judged']}</b><span>rule+file groups confirmed by "
                 f"qcc</span></div>")
        warn = ""
    else:
        stats, warn = "", f"<p class=warn>{e(s['warning'])}.</p>"
    cap = "<br>".join(e(x) for x in headline_lines(s)[1:])
    link = f' · <a href="{e(scan_href)}">scan report</a>' if scan_href else ""
    return f"""<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>shimyard verify: {e(doc['project'])}</title>
<style>{CSS}</style></head><body><main>
<h1>{e(doc['project'])} under qcc</h1>
<p class=sub>{e(doc['root'])} @ {e(doc['commit'])} · qcc {e(doc['qcc'])} · units from {e(doc['units_from'])} ·
qcc compiled {s['qcc_ok']} of {s['units']}, host gcc {e(doc['host_compiler'])} compiled {s['host_ok']}{link}</p>
{warn}<div class=stats>{stats}</div><p class=cap>{cap}</p>
<h2>QNX-only compiler errors, by root cause</h2><div class=wrap><table><tr><th>where</th><th>kind</th><th>qcc says</th>
<th>scan</th></tr>{''.join(rows)}</table></div>
<h2>Scan findings (configured with qcc's macros)</h2><div class=wrap><table><tr><th>rule</th><th>where</th><th>symbol</th>
<th>status</th><th>matching error</th></tr>{frows}</table></div></main></body></html>"""
