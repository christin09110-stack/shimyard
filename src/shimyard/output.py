"""Report formats: text (terminal), JSON, SARIF 2.1.0 (VS Code / GitHub code scanning), HTML.

Text and HTML group findings by rule and then by file, so 270 uses of one struct
in can-utils read as "SocketCAN: 31 files", not 270 lines. Rules are ordered by
porting points (the biggest job first), and both show what was deliberately
not reported (code inside `#ifdef __linux__`, already-QNX branches, feature tests).
"""
from __future__ import annotations

import hashlib
import html
import json
import re
from collections import Counter, defaultdict
from pathlib import Path

from . import __version__
from .model import CATEGORIES
from .scanner import fix_text

LEVEL = {"error": "error", "warning": "warning", "note": "note"}
SEV_ORDER = ("error", "warning", "note")
# Include guards (`#ifndef FOO_H`) are not interesting context for a reader.
_INCLUDE_GUARD = re.compile(r"^!?\(?!?defined\((\w+?_(H|HPP|HH|H_|H__|INCLUDED|INCLUDED_)|_+\w+_H_*)\)\)?$")


def _by_rule(rules):
    return {r.id: r for r in rules}


def group_severity(files: dict) -> str:
    """The most severe finding in a rule group (likely-optional errors are already warnings)."""
    sevs = {f.severity for fs in files.values() for f in fs}
    return next(s for s in SEV_ORDER if s in sevs)


def group_messages(files: dict, n: int = 2) -> list[str]:
    """The QNX-specific sentences (the rule's message), distinct ones first, at most n."""
    out: list[str] = []
    for fs in files.values():
        for f in sorted(fs, key=lambda f: f.line):
            m = re.sub(r" \(and \d+ more uses in this file\)| \(inside a macro body\)", "", f.message)
            if m not in out:
                out.append(m)
    return out[:n]


def _counts(res) -> str:
    """Counts of the findings that need work; likely-optional ones are counted apart, not in them."""
    c = Counter(f.severity for f in res.findings if not f.feature_guarded)
    opt = sum(f.feature_guarded for f in res.findings)
    return (f"{c['error']} errors, {c['warning']} warnings, {c['note']} notes"
            + (f", plus {opt} likely optional (inside HAVE_/WITH_ tests or Linux backend files, listed last)"
               if opt else ""))


def config_hint(res) -> str:
    """When findings sit in HAVE_*/USE_* chains, `scan` cannot know which branch QNX compiles."""
    if res.configured or not any(f.feature_guarded or f.rule == "PS302" for f in res.findings):
        return ""
    return ("Hint: this project chooses code with HAVE_/USE_ macros (or #error chains). For the branches a QNX "
            "build really compiles, run `shimyard scan --qnx-macros --config-header <its config.h>` (or -D the "
            "macros), or `shimyard verify`, which does it from the real build.")


from .files import TEST_PATH as _TEST_PATH  # noqa: E402


def group_kind(files: dict) -> int:
    """0: product code; 1: only in tests, demos and examples; 2: likely optional (listed last)."""
    if all(f.feature_guarded for fs in files.values() for f in fs):
        return 2
    return 1 if all(_TEST_PATH.search(p) for p in files) else 0


def _ordered_groups(res, rules, eff):
    """[(rule, {path: [findings]})]: product code first (biggest porting job first), then rules that
    fire only in tests/demos, then likely-optional ones."""
    by = _by_rule(rules)
    groups: dict = defaultdict(lambda: defaultdict(list))
    for f in res.findings:
        groups[f.rule][f.path].append(f)
    order = sorted(groups, key=lambda rid: (group_kind(groups[rid]), -eff["per_rule"].get(rid, 0),
                                            SEV_ORDER.index(group_severity(groups[rid])), rid))
    return [(by[rid], groups[rid]) for rid in order]


def _rule_fixes(rule, files: dict) -> tuple[str, list[tuple[str, list[str]]]]:
    """The rule's general fix, plus per-symbol advice where findings differ (e.g. one note per header)."""
    fx: dict = defaultdict(list)
    for fs in files.values():
        for f in fs:
            if f.symbol not in fx[f.fix]:
                fx[f.fix].append(f.symbol)
    if len(fx) == 1:
        return next(iter(fx)), []
    general = fix_text(rule, "")
    extra = [(t[len(general):].strip() if t.startswith(general) else t, syms) for t, syms in fx.items()]
    return general, [(t, syms) for t, syms in extra if t]


def shown_guard(guard: list[str]) -> list[str]:
    return [c for c in guard if not _INCLUDE_GUARD.match(c.replace(" ", ""))]


def _suppressed_line(res) -> str:
    parts = [f"{n} {why}" for why, n in res.suppressed.most_common()]
    skipped = Counter(r for _, r in res.skipped)
    parts += [f"{n} files skipped: {why}" for why, n in skipped.most_common()]
    return "; ".join(parts)


def to_json(res, rules, eff) -> str:
    return json.dumps({
        "tool": "shimyard", "version": __version__, "root": res.root,
        "files_scanned": res.files_scanned, "c_files": res.c_files, "build_files": res.build_files,
        "effort": eff, "findings": [f.to_dict() for f in res.findings],
        "not_reported": dict(res.suppressed),
        "skipped": [{"path": p, "reason": r} for p, r in res.skipped],
    }, indent=1)


def _fingerprint(f) -> str:
    h = hashlib.sha256(f"{f.rule}|{f.path}|{f.symbol}|{f.snippet}".encode()).hexdigest()
    return h[:32]


def to_sarif(res, rules, eff) -> str:
    by = _by_rule(rules)
    used = sorted({f.rule for f in res.findings})
    sarif_rules = []
    for rid in used:
        r = by[rid]
        d = {
            "id": r.id, "name": r.name, "shortDescription": {"text": r.title},
            "fullDescription": {"text": re.sub(r"\s+", " ", r.fix.replace("{note}", "")).strip()},
            "help": {"text": r.fix, "markdown": f"**Fix:** {r.fix}\n\nDocs: " + ", ".join(r.docs)},
            "defaultConfiguration": {"level": LEVEL[r.severity]},
            "properties": {"category": CATEGORIES[r.category], "confidence": r.confidence,
                           "evidence": r.evidence},
        }
        if r.docs:
            d["helpUri"] = r.docs[0]
        sarif_rules.append(d)
    idx = {rid: i for i, rid in enumerate(used)}
    results = []
    for f in res.findings:
        text = f.message + (" (inside a feature test; may already be optional)" if f.feature_guarded else "")
        results.append({
            "ruleId": f.rule, "ruleIndex": idx[f.rule], "level": LEVEL[f.severity],
            "message": {"text": f"{text} Fix: {f.fix}"},
            "locations": [{"physicalLocation": {
                "artifactLocation": {"uri": f.path, "uriBaseId": "SRCROOT"},
                "region": {"startLine": f.line, "startColumn": f.column, "endLine": f.end_line,
                           "snippet": {"text": f.snippet}}}}],
            "partialFingerprints": {"shimyardFinding/v1": _fingerprint(f)},
            "properties": {"guard": f.guard, "confidence": f.confidence},
        })
    root_uri = Path(res.root).resolve().as_uri().rstrip("/") + "/"
    return json.dumps({
        "$schema": "https://json.schemastore.org/sarif-2.1.0.json", "version": "2.1.0",
        "runs": [{"tool": {"driver": {"name": "shimyard", "version": __version__, "rules": sarif_rules}},
                  "originalUriBaseIds": {"SRCROOT": {"uri": root_uri}},
                  "results": results,
                  "properties": {"porting_points": eff["points"], "not_reported": dict(res.suppressed)}}],
    }, indent=1)


def _lines_list(fs, n=6) -> str:
    ls = sorted({f.line for f in fs})
    s = ", ".join(str(x) for x in ls[:n])
    return s + (f" +{len(ls) - n}" if len(ls) > n else "")


def to_text(res, rules, eff, max_files: int = 8) -> str:
    out = [f"shimyard {__version__}: {res.root}",
           f"{res.files_scanned} files ({res.c_files} C/C++, {res.build_files} build). "
           f"{_counts(res)}; {eff['rules_fired']} rules with work to do. "
           f"Porting estimate: {eff['points']} points."]
    sup = _suppressed_line(res)
    if sup:
        out.append(f"Not reported: {sup}.")
    hint = config_hint(res)
    if hint:
        out.append(hint)
    out.append("")
    shown_kind = 0
    for r, files in _ordered_groups(res, rules, eff):
        n = sum(len(v) for v in files.values())
        kind = group_kind(files)
        optional = kind == 2
        if kind > shown_kind:
            out += [["", "-- only in tests, demos and examples --",
                     "-- likely optional: only inside HAVE_/WITH_ feature tests or Linux backend files --"][kind], ""]
            shown_kind = kind
        sev = "OPTION" if optional else group_severity(files).upper()
        out.append(f"{sev:7s} {r.id} {r.title}  [{n} in {len(files)} files, "
                   f"{eff['per_rule'].get(r.id, 0)} pts, basis: {r.confidence}]"
                   + ("  (all inside HAVE_/WITH_ feature tests: likely optional)" if optional else ""))
        for msg in group_messages(files):
            out.append(f"    {msg}")
        ranked = sorted(files.items(), key=lambda kv: (-len(kv[1]), kv[0]))
        width = min(max(len(p) for p, _ in ranked[:max_files]), 48)
        for path, fs in ranked[:max_files]:
            first = min(fs, key=lambda f: f.line)
            out.append(f"    {path:{width}s}  line {_lines_list(fs):18s} {first.snippet[:70]}")
        if len(ranked) > max_files:
            out.append(f"    ... {len(ranked) - max_files} more files")
        general, specific = _rule_fixes(r, files)
        out.append(f"    fix: {general}")
        for fx, syms in specific:
            out.append(f"      {', '.join(syms[:4])}: {fx}")
        if r.docs:
            out.append(f"    docs: {r.docs[0]}")
        out.append("")
    return "\n".join(out)


def to_html(res, rules, eff, source_url: str | None = None) -> str:
    """source_url: optional template such as https://github.com/o/r/blob/main/{path}#L{line}."""
    e = html.escape
    c = Counter(f.severity for f in res.findings if not f.feature_guarded)
    root = Path(res.root).resolve()

    def href(path, line):
        if source_url:
            return source_url.replace("{path}", path).replace("{line}", str(line))
        return (root / path).as_uri()

    sections = []
    for r, files in _ordered_groups(res, rules, eff):
        n = sum(len(v) for v in files.values())
        rows = []
        for path, fs in sorted(files.items(), key=lambda kv: (-len(kv[1]), kv[0]))[:15]:
            fs = sorted(fs, key=lambda f: f.line)
            first = fs[0]
            g = shown_guard(first.guard)
            lines = " ".join(f'<a href="{e(href(path, f.line))}">{f.line}</a>' for f in fs[:12])
            more = f" +{len(fs) - 12}" if len(fs) > 12 else ""
            rows.append(f"<tr><td class=path>{e(path)}</td><td class=n>{len(fs)}</td><td class=ln>{lines}{more}</td>"
                        f"<td class=snip>{e(first.snippet[:110])}"
                        + (f"<span class=guard>inside {e(' && '.join(g))}</span>" if g else "") + "</td></tr>")
        extra = f"<tr><td colspan=4 class=more>{len(files) - 15} more files</td></tr>" if len(files) > 15 else ""
        general, specific = _rule_fixes(r, files)
        fixhtml = f"<p class=fix>{e(general)}</p>" + "".join(
            f"<p class='fix per'><code>{e(', '.join(s[:4]))}</code> {e(fx)}</p>" for fx, s in specific)
        docs = " ".join(f'<a href="{e(d)}">{e(d.split("/")[-1] or d)}</a>' for d in r.docs)
        sev = group_severity(files)
        optional = all(f.feature_guarded for fs in files.values() for f in fs)
        msgs = "".join(f"<p class=msg>{e(m)}</p>" for m in group_messages(files))
        opt = "<p class=opt>All inside HAVE_/WITH_ feature tests or Linux backend files: likely optional.</p>" if optional else ""
        sections.append(f"""<section class="issue {sev}" id="{r.id}">
<header><span class=sev>{sev}</span><h2>{e(r.title)}</h2><span class=id>{r.id}</span>
<span class=pts>{eff['per_rule'].get(r.id, 0)} pts</span></header>
{msgs}{opt}{fixhtml}
<table class=locs><thead><tr><th>file</th><th>uses</th><th>lines</th><th>first use</th></tr></thead>
<tbody>{''.join(rows)}{extra}</tbody></table>
<footer>{n} findings in {len(files)} files · {e(CATEGORIES[r.category])} · basis: {e(r.confidence)}
{(' · docs ' + docs) if docs else ''}</footer></section>""")
    toc = "".join(f'<li><a href="#{r.id}"><span class="dot {group_severity(fs)}"></span>{e(r.title)}</a>'
                  f'<span>{eff["per_rule"].get(r.id, 0)}</span></li>' for r, fs in _ordered_groups(res, rules, eff)[:12])
    sup = _suppressed_line(res)
    supp = f"<p class=sup><b>Not reported, by design:</b> {e(sup)}.</p>" if sup else ""
    return f"""<!doctype html><html lang=en><meta charset=utf-8><title>shimyard: {e(res.root)}</title>
<style>
:root{{--paper:#f5f1e8;--ink:#1d1b16;--rule:#cfc6b4;--err:#b3261e;--warn:#a15c00;--note:#3d5a80;--mono:ui-monospace,Menlo,Consolas,monospace}}
body{{background:var(--paper);color:var(--ink);font:15px/1.5 Charter,"Bitstream Charter",Georgia,serif;margin:0}}
main{{max-width:1080px;margin:0 auto;padding:40px 28px 80px}}
h1{{font:600 30px/1.2 var(--mono);letter-spacing:-.5px;margin:0 0 6px}}
.sub{{color:#6b6355;margin:0 0 26px;font-family:var(--mono);font-size:13px}}
.stats{{display:flex;gap:34px;border-top:2px solid var(--ink);border-bottom:1px solid var(--rule);padding:16px 0;margin-bottom:14px}}
.stats div b{{display:block;font:600 34px/1 var(--mono)}} .stats div span{{font-size:13px;color:#6b6355}}
.sup{{font-size:13px;color:#4a443a;margin:0 0 22px;max-width:90ch}}
.start{{border:1px solid var(--rule);padding:12px 18px;margin:0 0 32px}} .start h3{{font:600 13px var(--mono);text-transform:uppercase;letter-spacing:1px;margin:0 0 6px}}
.start ol{{margin:0;padding-left:20px;columns:2;column-gap:36px;font-size:14px}} .start li{{break-inside:avoid;display:flex;justify-content:space-between;gap:10px}}
.start li span{{font:12px var(--mono);color:#6b6355}} .start a{{color:var(--ink);text-decoration:none}}
.dot{{display:inline-block;width:8px;height:8px;border-radius:50%;margin-right:7px;background:var(--note)}}
.dot.error{{background:var(--err)}} .dot.warning{{background:var(--warn)}}
.issue{{border-left:4px solid var(--rule);padding:4px 0 4px 18px;margin:0 0 30px}}
.issue.error{{border-color:var(--err)}} .issue.warning{{border-color:var(--warn)}} .issue.note{{border-color:var(--note)}}
.issue header{{display:flex;align-items:baseline;gap:12px;flex-wrap:wrap}}
.issue h2{{font-size:19px;margin:0}} .sev{{font:600 11px var(--mono);text-transform:uppercase;letter-spacing:1px}}
.error .sev{{color:var(--err)}} .warning .sev{{color:var(--warn)}} .note .sev{{color:var(--note)}}
.id,.pts{{font:12px var(--mono);color:#6b6355}} .pts{{margin-left:auto}}
.msg{{margin:6px 0 2px;max-width:78ch;color:#4a443a}} .opt{{margin:2px 0;font:12px var(--mono);color:var(--note)}}
.fix{{margin:6px 0 8px;max-width:78ch}} .fix:not(.per)::before{{content:"Fix: ";font-weight:600}} .fix.per{{margin:2px 0 4px 16px;font-size:14px}} .fix.per code{{font-family:var(--mono);font-size:12px;color:var(--note)}}
table.locs{{border-collapse:collapse;width:100%;font-size:13px}} .locs th{{text-align:left;font:600 11px var(--mono);color:#6b6355;border-bottom:1px solid var(--rule);padding:3px 8px 3px 0}}
.locs td{{padding:3px 10px 3px 0;border-top:1px dotted var(--rule);vertical-align:top}}
.path,.ln,.snip,.n{{font-family:var(--mono)}} .n{{text-align:right}} .snip{{color:#4a443a}} .ln a{{color:var(--note)}}
.guard{{display:block;font:12px var(--mono);color:var(--note)}} .more{{color:#6b6355}}
footer{{font-size:12px;color:#6b6355;margin-top:6px}} a{{color:var(--note)}}
</style><main>
<h1>shimyard</h1><p class=sub>{e(res.root)} · {res.files_scanned} files · QNX 8.0 pre-flight</p>
<div class=stats><div><b>{c['error']}</b><span>errors</span></div><div><b>{c['warning']}</b><span>warnings</span></div>
<div><b>{c['note']}</b><span>notes</span></div><div><b>{sum(f.feature_guarded for f in res.findings)}</b><span>likely optional</span></div><div><b>{eff['points']}</b><span>porting points</span></div></div>
{supp}
{('<nav class=start><h3>Start here: biggest jobs first</h3><ol>' + toc + '</ol></nav>') if toc else ''}
{''.join(sections) or '<p>No Linux-only constructs found.</p>'}
</main></html>"""
