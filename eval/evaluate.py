"""Score portscout against the real QNX ports, next to three grep baselines.

Ground truth: the hunks QNX engineers wrote in qnx-ports/aports patches that
mention QNX (`qnx_marked` in the index), applied to the upstream sources the
packages were built from, plus the shim and link flags each APKBUILD adds.

A hunk counts as FOUND only when a finding is RELATED to it:
  - the finding's symbol (function, macro, header, OS macro, build keyword)
    appears in the hunk's lines, and the finding is in the same file within
    +-WINDOW lines of a changed line; or
  - the hunk adds the fix the rule recommends (the header a needs-include rule
    names, the library a link rule names, a rule's `fix_tokens`, or a #define of
    the flagged name). Header and define fixes must be in the same file; link
    fixes may be anywhere in the package.
Proximity alone (a finding that happens to sit near a QNX hunk) no longer counts.

Metrics (dev while tuning, held-out exactly once at the end):
  hunk recall          found hunks / QNX hunks in scanned files (micro), and its per-package mean
  issue recall         an issue is one patch file of one package; found if any of its hunks is
                       found. Averaged per package so large patch sets do not dominate.
  precision (LB)       related findings / all findings in patched files. A lower bound: a finding
                       the port fixed some other way (shim, configure flag) has no hunk to land on.
  walls                per package, the shims and libraries the APKBUILD adds (-lepoll, -lsocket,
                       -lregex, -lfsnotify, liblocale-shim ...). Recall = walls portscout flags
                       anywhere in the package (optional findings count: a shim can make an
                       optional backend buildable, as -leventfd does for libevent); precision = flagged walls that are real.

Baselines, scored by exactly the same rules:
  grep-os-if     every #if/#ifdef/#elif line that names an OS macro (tokens: the OS names)
  grep-if        every #if/#ifdef/#elif line (tokens: every identifier on the line)
  grep-names     every line that contains any name from portscout's own catalogue, as plain
                 text: no parsing, no #if evaluation (an ablation of the scanner)

  python eval/evaluate.py --split dev --out eval/dev.json
"""
from __future__ import annotations

import argparse
import importlib.metadata as md
import json
import re
import subprocess
import sys
import os
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
WINDOW = 5
STOP = {"defined", "if", "ifdef", "ifndef", "elif", "else", "endif", "include", "define", "undef", "int",
        "char", "void", "return", "const", "static", "struct", "unsigned", "long", "NULL", "sizeof", "h",
        "sys", "STREQUAL", "MATCHES", "EQUAL", "NOT", "AND", "OR", "endif", "set", "in", "the", "and",
        "or", "not", "is", "to", "of", "a", "error", "true", "false", "case", "esac", "then", "fi"}
IDENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
HDR = re.compile(r"#\s*include\s*[<\"]([^>\"]+)[>\"]")
IF_LINE = re.compile(r"^\s*#\s*(if|ifdef|ifndef|elif)\b")
OS_RX = re.compile(r"\b(__linux__|__linux|linux|_WIN32|WIN32|__APPLE__|__MACH__|__FreeBSD__|__NetBSD__|"
                   r"__OpenBSD__|__DragonFly__|__sun|__sun__|_AIX|__MVS__|__CYGWIN__|__ANDROID__|__GLIBC__|"
                   r"_MSC_VER|__MINGW32__|__HAIKU__|BSD|__GNU__|__EMSCRIPTEN__)\b")
WALLS = {  # name: (regex over APKBUILD text and added patch lines, portscout rules that flag it)
    "epoll": (r"-lepoll\b", {"PS101", "PS102"}),
    "timerfd": (r"-ltimerfd\b", {"PS104"}),
    "eventfd": (r"-leventfd\b", {"PS103"}),
    "socket": (r"-lsocket\b|(target_link_libraries|link_args|LIBS|LDADD|dependency)\b.*\bsocket\b", {"PS604"}),
    "regex": (r"-lregex\b", {"PS605"}),
    "fsnotify": (r"-lfsnotify\b", {"PS106", "PS606"}),
    "locale-shim": (r"liblocale-shim|-llocale", {"PS219"}),
    "sysv-ipc-shim": (r"libsysv-ipc-shim|-lsysv-ipc", {"PS123"}),
}


def tokens(text: str) -> set[str]:
    t = {x for x in IDENT.findall(text) if x not in STOP and len(x) > 2}
    t |= set(HDR.findall(text))
    return t


def changed_old_lines(h: dict) -> list[int]:
    out, ln = [], h["old_start"]
    for l in h["lines"]:
        tag = l[:1]
        if tag == " ":
            ln += 1
        elif tag == "-":
            out.append(ln)
            ln += 1
        elif tag == "+":
            out += [max(ln - 1, 1), ln]
    return sorted(set(out)) or [h["old_start"]]


class Hunk:
    def __init__(self, patch: str, rel: str, h: dict):
        self.patch, self.rel = patch, rel
        self.lines = changed_old_lines(h)
        self.lo, self.hi = min(self.lines) - WINDOW, max(self.lines) + WINDOW
        body = [l[1:] for l in h["lines"] if l[:1] in " +-"]
        self.tokens = tokens("\n".join(body))
        self.added = "\n".join(l[1:] for l in h["lines"] if l[:1] == "+")
        self.added_tokens = tokens(self.added)


class Flag:
    """One reported location: a portscout finding or a baseline grep hit."""
    __slots__ = ("path", "line", "tokens", "rule", "fix_tokens", "fix_scope")

    def __init__(self, path, line, toks, rule="", fix_tokens=(), fix_scope=""):
        self.path, self.line, self.tokens, self.rule = path, line, toks, rule
        self.fix_tokens, self.fix_scope = set(fix_tokens), fix_scope


def related(f: Flag, h: Hunk) -> bool:
    if f.path == h.rel and h.lo <= f.line <= h.hi and f.tokens & h.tokens:
        return True
    # the hunk defines the flagged name in the same file (#ifndef SA_RESTART / #define SA_RESTART 0)
    if f.path == h.rel and f.rule and any(re.search(rf"#\s*define\s+{re.escape(t)}\b", h.added) for t in f.tokens):
        return True
    if f.fix_tokens and f.fix_tokens & h.added_tokens:
        return f.fix_scope == "package" or f.path == h.rel
    return False


def rule_fix_tokens(rule) -> tuple[set, str]:
    m = rule.match or {}
    if rule.fix_tokens:
        return set(rule.fix_tokens), "file"
    for k in ("needs_include", "calls_need_header"):
        if m.get(k):
            return {m[k]["header"]}, "file"
    if m.get("project_link"):
        lib = m["project_link"]["library"]
        return {lib}, "package"
    return set(), ""


def score(flags: list[Flag], hunks: list[Hunk]) -> dict:
    by_file = defaultdict(list)
    for f in flags:
        by_file[f.path].append(f)
    pkg_flags = [f for f in flags if f.fix_scope == "package"]
    found = []
    for h in hunks:
        cand = by_file.get(h.rel, []) + pkg_flags
        found.append(any(related(f, h) for f in cand))
    files = {h.rel for h in hunks}
    in_patched = [f for f in flags if f.path in files]
    rel_f = sum(any(related(f, h) for h in hunks if h.rel == f.path or f.fix_scope == "package") for f in in_patched)
    issues = defaultdict(list)
    for h, ok in zip(hunks, found):
        issues[h.patch].append(ok)
    return {"hunks": len(hunks), "found": sum(found), "issues": len(issues),
            "issues_found": sum(any(v) for v in issues.values()),
            "in_patched": len(in_patched), "related": rel_f, "flags_total": len(flags)}


def grep_baselines(root: Path, files: set[str], names: frozenset, all_files: list[str]) -> dict:
    """grep-names covers every C/C++ file (for walls); the #if baselines only need patched files."""
    out = {"grep-os-if": [], "grep-if": [], "grep-names": []}
    for rel in all_files:
        try:
            text = (root / rel).read_text(errors="replace")
        except OSError:
            continue
        any_name = not names.isdisjoint(IDENT.findall(text))
        if not any_name and rel not in files:
            continue
        for i, ln in enumerate(text.splitlines(), 1):
            if rel in files and IF_LINE.match(ln):
                out["grep-if"].append(Flag(rel, i, tokens(ln)))
                oss = set(OS_RX.findall(ln))
                if oss:
                    out["grep-os-if"].append(Flag(rel, i, oss))
            if any_name:
                hits = names.intersection(IDENT.findall(ln))
                if hits:
                    out["grep-names"].append(Flag(rel, i, set(hits)))
    return out


def walls_of(pkg: dict, aports: Path) -> set[str]:
    text = ""
    apk = aports / pkg["repo"] / pkg["pkg"] / "APKBUILD"
    if apk.is_file():
        text += apk.read_text(errors="replace")
    for pt in pkg["patches"]:
        for f in pt["files"]:
            for h in f["hunks"]:
                text += "\n" + "\n".join(l[1:] for l in h["lines"] if l[:1] == "+")
    return {w for w, (rx, _) in WALLS.items() if re.search(rx, text)}


def versions() -> dict:
    v = {}
    for p in ("tree-sitter", "tree-sitter-c", "tree-sitter-cpp", "PyYAML"):
        try:
            v[p] = md.version(p)
        except md.PackageNotFoundError:
            v[p] = None
    return v


CTX: dict = {}


def _work(p: dict):
    """Score one package (runs in a worker process; CTX is inherited through fork)."""
    a, rules, by_rule, names, detectors = CTX["a"], CTX["rules"], CTX["by_rule"], CTX["names"], CTX["detectors"]
    scan, effort, _lang_of, scanned_kind = CTX["scan"], CTX["effort"], CTX["lang_of"], CTX["scanned_kind"]
    rs = defaultdict(lambda: [0, 0])
    # the detector keeps its pre-rename key "portscout" so new runs compare with the frozen ones
    wl = {d: {"real": 0, "flagged": 0, "flagged_real": 0} for d in ("portscout", "grep-names")}
    src = Path(a.cache) / "src" / p["pkg"]
    tops = [d for d in src.iterdir() if d.is_dir()]
    if len(tops) != 1:
        return None
    root = tops[0]
    hunks: list[Hunk] = []
    for pt in p["patches"]:
        for f in pt["files"]:
            path = f["old_path"] if f["old_path"] != "/dev/null" else f["new_path"]
            rel = "/".join(path.split("/")[1:])
            if not scanned_kind(rel) or not (root / rel).exists():
                continue
            for h in f["hunks"]:
                if h.get("qnx_marked"):
                    hunks.append(Hunk(pt["name"], rel, h))
    res = scan(root, rules)
    flags = {"portscout": []}
    for fd in res.findings:
        ft, scope = rule_fix_tokens(by_rule[fd.rule])
        toks = tokens(fd.symbol) | ({fd.symbol} if fd.symbol.endswith((".h", ".hpp")) else set())
        flags["portscout"].append(Flag(fd.path, fd.line, toks, fd.rule, ft, scope))
    files = {h.rel for h in hunks}
    all_files = [x.relative_to(root).as_posix() for x in sorted(root.rglob("*"))
                 if x.is_file() and _lang_of(x) is not None]
    if not a.no_baselines:
        flags.update(grep_baselines(root, files, names, all_files))
    # walls: shims and link flags the real port needed
    real = walls_of(p, Path(a.aports))
    fired = {fd.rule for fd in res.findings}
    grep_names = {t for f in flags.get("grep-names", []) for t in f.tokens}
    for d in wl:
        if d == "grep-names" and a.no_baselines:
            continue
        for w, (_, wr) in WALLS.items():
            if d == "portscout":
                hit = bool(fired & wr)
            else:
                wn = set()
                for rid in wr:
                    m = by_rule[rid].match or {}
                    wn |= set(m.get("calls") or []) | set((m.get("project_link") or {}).get("calls") or [])
                hit = bool(grep_names & wn)
            wl[d]["real"] += w in real
            wl[d]["flagged"] += hit
            wl[d]["flagged_real"] += hit and w in real
    row = {"pkg": p["pkg"], "points": effort(res.findings, rules)["points"],
           "hunk_lines": sum(len(h.lines) for h in hunks), "walls": sorted(real),
           "walls_flagged": sorted(w for w, (_, wr) in WALLS.items() if fired & wr),
           "findings_total": len(res.findings)}
    if hunks:
        for d in detectors:
            row[d] = score(flags[d], hunks)
        for f in flags["portscout"]:
            if f.path in files:
                rs[f.rule][1] += 1
                rs[f.rule][0] += any(related(f, h) for h in hunks
                                             if h.rel == f.path or f.fix_scope == "package")
    return row, dict(rs), wl, len(res.findings)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--split", required=True, choices=["dev", "heldout"],
                    help="dev while tuning; heldout exactly once, after tuning is frozen and committed")
    cache_root = Path(os.environ.get("SHIMYARD_CACHE", HERE.parent / "cache"))  # see INSTALL.md
    ap.add_argument("--cache", default=str(cache_root / "upstream"))
    ap.add_argument("--aports", default=str(cache_root / "aports"))
    ap.add_argument("--index", default=str(HERE.parent / "corpus" / "data" / "aports-index.json"))
    ap.add_argument("--src", default=str(HERE.parent / "src"), help="portscout source tree to score")
    ap.add_argument("--no-baselines", action="store_true")
    ap.add_argument("--jobs", type=int, default=4, help="packages scored in parallel")
    ap.add_argument("--out")
    a = ap.parse_args()

    sys.path.insert(0, a.src)
    from shimyard import __version__
    from shimyard.model import load_rules
    from shimyard.scanner import BUILD_GLOBS, _lang_of, _match_glob, effort, scan

    def scanned_kind(path: str) -> bool:
        return _lang_of(Path(path)) is not None or _match_glob(path.rsplit("/", 1)[-1], BUILD_GLOBS)

    rules = load_rules()
    by_rule = {r.id: r for r in rules}
    names = set()
    for r in rules:
        m = r.match or {}
        for k in ("calls", "symbols", "types", "cxx_calls"):
            names |= set(m.get(k) or [])
    names = frozenset(names)
    idx = json.load(open(a.index))
    fetch = {}
    for l in open(Path(a.cache) / "fetch.jsonl"):
        r = json.loads(l)
        fetch[r["pkg"]] = r
    pkgs = [p for p in idx["packages"] if p["split"] == a.split and fetch.get(p["pkg"], {}).get("status") == "ok"]

    detectors = ["portscout"] + ([] if a.no_baselines else ["grep-os-if", "grep-if", "grep-names"])
    CTX.update(a=a, rules=rules, by_rule=by_rule, names=names, detectors=detectors, scan=scan, effort=effort,
               lang_of=_lang_of, scanned_kind=scanned_kind)
    per_pkg = []
    walls = {d: {"real": 0, "flagged": 0, "flagged_real": 0} for d in ("portscout", "grep-names")}
    rule_stats = defaultdict(lambda: [0, 0])  # rule -> [related, in patched files]
    import multiprocessing as mp
    with mp.get_context("fork").Pool(a.jobs) as pool:
        for out in pool.imap(_work, pkgs):
            if out is None:
                continue
            row, rs, wl, nfind = out
            for k, (x, y) in rs.items():
                rule_stats[k][0] += x
                rule_stats[k][1] += y
            for d in walls:
                for k in walls[d]:
                    walls[d][k] += wl[d][k]
            per_pkg.append(row)
            s = row.get("portscout")
            print(f"{row['pkg']:28s} " + (f"hunks {s['found']:3d}/{s['hunks']:<3d} issues {s['issues_found']}/{s['issues']} "
                                          if s else "no scanned QNX hunks ") +
                  f"findings {nfind:4d} walls {row['walls_flagged']}/{row['walls']}", flush=True)

    scored = [q for q in per_pkg if "portscout" in q]

    def summary_for(d):
        tot = defaultdict(int)
        for q in scored:
            for k, v in q[d].items():
                tot[k] += v
        n = len(scored)
        rnd = lambda x: round(x, 3)  # noqa: E731
        return {
            "hunk_recall": rnd(tot["found"] / tot["hunks"]) if tot["hunks"] else None,
            "hunk_recall_per_package_mean": rnd(sum(q[d]["found"] / q[d]["hunks"] for q in scored) / n) if n else None,
            "issue_recall_per_package_mean": rnd(sum(q[d]["issues_found"] / q[d]["issues"] for q in scored) / n) if n else None,
            "issues": tot["issues"], "issues_found": tot["issues_found"],
            "hunks": tot["hunks"], "hunks_found": tot["found"],
            "precision_lower_bound": rnd(tot["related"] / tot["in_patched"]) if tot["in_patched"] else None,
            "flags_in_patched_files": tot["in_patched"], "related_flags": tot["related"],
            "flags_total": tot["flags_total"],
        }

    def spearman(xs, ys):
        def ranks(v):
            order = sorted(range(len(v)), key=lambda i: v[i])
            r = [0.0] * len(v)
            i = 0
            while i < len(order):
                j = i
                while j + 1 < len(order) and v[order[j + 1]] == v[order[i]]:
                    j += 1
                for k in range(i, j + 1):
                    r[order[k]] = (i + j) / 2
                i = j + 1
            return r
        if len(xs) < 3:
            return None
        x, y = ranks(xs), ranks(ys)
        n = len(x)
        mx, my = sum(x) / n, sum(y) / n
        cov = sum((p - mx) * (q - my) for p, q in zip(x, y))
        vx = sum((p - mx) ** 2 for p in x) ** 0.5
        vy = sum((q - my) ** 2 for q in y) ** 0.5
        return round(cov / (vx * vy), 3) if vx and vy else None

    def wall_summary(w):
        return {**w, "recall": round(w["flagged_real"] / w["real"], 3) if w["real"] else None,
                "precision": round(w["flagged_real"] / w["flagged"], 3) if w["flagged"] else None}

    try:
        commit = subprocess.run(["git", "-C", a.src, "rev-parse", "--short", "HEAD"], capture_output=True,
                                text=True).stdout.strip()
    except OSError:
        commit = None
    summary = {
        "split": a.split, "metric": "related-hit v3 (token-related, +-%d lines, or the recommended fix)" % WINDOW,
        "portscout_version": __version__, "portscout_commit": commit, "versions": versions(),
        "aports_commit": idx["aports_commit"], "packages_scanned": len(per_pkg),
        "packages_with_scanned_qnx_hunks": len(scored),
        "results": {d: summary_for(d) for d in detectors},
        "walls": {d: wall_summary(w) for d, w in walls.items() if not (d == "grep-names" and a.no_baselines)},
        "effort_vs_patch_lines_spearman": spearman([q["points"] for q in scored], [q["hunk_lines"] for q in scored]),
        "per_rule": {k: {"related": v[0], "in_patched_files": v[1], "title": by_rule[k].title}
                     for k, v in sorted(rule_stats.items())},
        "per_package": per_pkg,
    }
    print(json.dumps({k: v for k, v in summary.items() if k not in ("per_rule", "per_package")}, indent=1))
    if a.out:
        Path(a.out).write_text(json.dumps(summary, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
