"""Walk a source tree and apply the rule catalogue.

C and C++ files are parsed with tree-sitter so that every finding knows the
`#if` chain around it (ppeval.guard_of): code that QNX never compiles, or that
is already inside a QNX-only branch, is not reported. Build files are matched
with the catalogue's regexes, line by line.

What is deliberately not reported:
- a use inside a branch QNX never compiles (`#ifdef __linux__`), or inside the
  QNX branch itself (except for the QNX 7 -> 8 migration rules, which look
  only there);
- a name tested by the preprocessor (`#ifdef SA_RESTART`, `defined(O_DIRECT)`):
  a feature test is the fix, not the problem;
- a name the file defines itself (`#ifndef IOV_MAX` / `#define IOV_MAX 1024`,
  or a local `strchrnul()` fallback);
- a use inside `#ifdef SYMBOL` for the same symbol;
- quoted project headers (`#include "util.h"`) for the include rules;
- vendored copies of kernel headers and gnulib, which already handles QNX.
"""
from __future__ import annotations

import fnmatch
import os
import re
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path

import tree_sitter_c
import tree_sitter_cpp
from tree_sitter import Language, Node, Parser

from .facts import FileFacts, _lang_of, _txt, collect  # noqa: F401 (_lang_of is used by eval)
from .files import GENERATED_M4, TEST_PATH, _self_guarded, line_conditions, BUILD_GLOBS, MAX_BYTES, SKIP_DIRS, _gnulib_dirs, _match_glob, _skip_file, is_data_table  # noqa: F401
from .model import Finding, Rule
from .oslist import platform_list_findings
from .matchers import apply_extra, defined_in, links_library
from .reach import ProjectIncludes
from .ppeval import Config, guard_of, using_config

# A source file named after the Linux mechanism it wraps (libuv src/unix/linux.c, nginx
# ngx_epoll_module.c, mosquitto mux_epoll.c) is a backend the build only compiles on Linux. Its
# findings are reported but marked optional, like code inside a HAVE_/USE_ feature test.
BACKEND_FILE = re.compile(r"(^|[/_-])(linux|epoll|inotify|eventfd|timerfd|signalfd|netlink)[^/]*\.(c|cc|cpp|cxx)$", re.I)
MIGRATION = "qnx-migration"

_C = Language(tree_sitter_c.language())
_CXX = Language(tree_sitter_cpp.language())
_PARSERS = {"c": Parser(_C), "cpp": Parser(_CXX)}

@dataclass
class ScanResult:
    root: str
    files_scanned: int = 0
    c_files: int = 0
    build_files: int = 0
    findings: list = field(default_factory=list)
    skipped: list = field(default_factory=list)       # (path, reason)
    suppressed: Counter = field(default_factory=Counter)  # reason -> count of findings not reported
    configured: bool = False   # scanned with real macros (scan -D/--config-header, verify)


def _note_for(rule: Rule, symbol: str) -> str:
    for pat, note in (rule.include_notes or {}).items():
        if symbol == pat or fnmatch.fnmatchcase(symbol, pat):
            return note
    return ""


def fix_text(rule: Rule, symbol: str = "") -> str:
    """The rule's fix with {note} (per-header advice) and {symbol} filled in."""
    note = _note_for(rule, symbol) if symbol else ""
    out = rule.fix.replace("{note}", note).replace("{symbol}", symbol.split()[0] if symbol else "")
    return re.sub(r"\s+", " ", out).strip()


class _Emitter:
    def __init__(self, facts: FileFacts, src: bytes, stats: Counter):
        self.facts, self.src, self.stats = facts, src, stats
        self.lines = src.splitlines()
        self.pp = line_conditions(self.lines)
        self.out: list[Finding] = []

    def emit(self, rule: Rule, node: Node, symbol: str, extra: str = "", line: int | None = None,
             severity: str | None = None, self_guard: bool = False, message: str | None = None) -> None:
        g = guard_of(node)
        # QNX-only names (migration rules, functions QNX 8.0 removed) are checked inside QNX branches too
        anywhere = rule.category == MIGRATION or bool(rule.match.get("anywhere"))
        if g.live == 0:
            self.stats["inside a branch QNX never compiles"] += 1
            return
        if g.qnx_specific and not anywhere:
            self.stats["already inside a QNX branch"] += 1
            return
        ln = line or node.start_point[0] + 1
        text_conds = self.pp[ln - 1] if 0 < ln <= len(self.pp) else ()
        if self_guard and (text_conds == ("#",) or _self_guarded(g.conditions + list(text_conds), symbol)):
            self.stats["inside a feature test for the same name"] += 1
            return
        snippet = self.lines[ln - 1].decode(errors="replace").strip() if 0 < ln <= len(self.lines) else ""
        msg = (message or rule.message).replace("{symbol}", symbol) + extra
        if line is not None:
            msg += " (inside a macro body)"
        optional = g.feature_guarded or bool(BACKEND_FILE.search(self.facts.path))
        sev = severity or rule.severity
        if optional and sev == "error":
            sev = "warning"   # likely optional: the build probably leaves this code out on QNX
        self.out.append(Finding(rule=rule.id, severity=sev, path=self.facts.path, line=ln,
                                column=node.start_point[1] + 1 if line is None else 1,
                                end_line=ln if line is not None else node.end_point[0] + 1,
                                snippet=snippet[:200], message=msg, symbol=symbol, guard=g.conditions,
                                feature_guarded=optional, confidence=rule.confidence,
                                fix=fix_text(rule, symbol)))


def apply_c_rules(rules: list[Rule], facts: FileFacts, src: bytes, stats: Counter | None = None,
                  project_defines: frozenset | set = frozenset()) -> list[Finding]:
    stats = stats if stats is not None else Counter()
    em = _Emitter(facts, src, stats)
    emit = em.emit
    calls: dict = {}
    for name, node, argc, line in facts.calls:
        calls.setdefault(name, []).append((node, argc, line))
    idents: dict = {}
    for name, node, line in facts.idents:
        idents.setdefault(name, []).append((node, line))
    types: dict = {}
    for name, node in facts.types:
        types.setdefault(name, []).append(node)
    local = facts.defined_names | facts.func_defs  # names the file provides itself

    def call_sites(c):
        return [] if c in local else calls.get(c, [])

    def ident_sites(s):
        return [] if s in local else idents.get(s, [])

    for r in rules:
        m = r.match or {}
        for pat in m.get("includes", []) or []:
            for h, node, system in facts.includes:
                if system and (h == pat or fnmatch.fnmatchcase(h, pat)):
                    emit(r, node, h)
        for c in m.get("calls", []) or []:
            for node, _, line in call_sites(c):
                emit(r, node, c, line=line, self_guard=True)
        for s in m.get("symbols", []) or []:
            for node, line in ident_sites(s):
                emit(r, node, s, line=line, self_guard=True)
        for ty in m.get("types", []) or []:
            if ty in local:
                continue
            for node in types.get(ty, []):
                emit(r, node, ty, self_guard=True)
        for pat in m.get("strings", []) or []:
            rx = re.compile(pat)
            for text, node in facts.strings:
                if rx.search(text):
                    emit(r, node, text)
        ni = m.get("needs_include")
        if ni and ni["header"] not in facts.included:
            uses = [(c, n, ln) for c in ni.get("calls", []) for n, argc, ln in call_sites(c) if ln is None]
            uses += [(s, n, ln) for s in ni.get("symbols", []) for n, ln in ident_sites(s) if ln is None]
            uses += [(t, n, None) for t in ni.get("types", []) if t not in local for n in types.get(t, [])]
            if uses:
                sym, node, _ = uses[0]
                emit(r, node, sym, f" (and {len(uses) - 1} more uses in this file)" if len(uses) > 1 else "")
        cnh = m.get("calls_need_header")
        if cnh and cnh["header"] not in facts.included:
            for c in cnh.get("calls", []):
                for node, _, line in call_sites(c):
                    emit(r, node, c, line=line)
        for c, want in (m.get("calls_with_argc") or {}).items():
            for node, argc, line in call_sites(c):
                if argc == want:
                    emit(r, node, c)
        for c, argval in (m.get("calls_with_arg") or {}).items():
            idx, rx = argval
            neg = rx.startswith("!")
            arx = re.compile(rx[1:] if neg else rx)
            for node, argc, line in call_sites(c):
                if line is None and argc > idx:
                    args = [a for a in node.child_by_field_name("arguments").named_children if a.type != "comment"]
                    if bool(arx.search(_txt(args[idx]))) != neg:
                        emit(r, node, c)
        for rx in m.get("field_access", []) or []:
            frx = re.compile(rx)
            for text, node in facts.fields:
                if frx.search(text):
                    emit(r, node, text)
        for c in m.get("int_from_call", []) or []:
            for name, node in facts.int_inits:
                if name == c:
                    emit(r, node, f"int = {c}()")
        cw = m.get("calls_without")
        if cw and not any(call_sites(u) or ident_sites(u) for u in cw.get("unless", [])) and (
                not cw.get("requires_any") or any(call_sites(q) or ident_sites(q) for q in cw["requires_any"])):
            for c in cw["calls"]:
                for node, _, line in call_sites(c):
                    if line is None:
                        emit(r, node, c)
                        break
        for s in m.get("struct_definitions", []) or []:
            for name, node in facts.structs:
                if name == s:
                    emit(r, node, s)
        for s in m.get("defines_unguarded", []) or []:
            for name, _, node in facts.defines:
                if name == s:
                    g = guard_of(node)
                    if not any(f"defined({s})" in c for c in g.conditions):
                        emit(r, node, s)
        for s, rx in (m.get("defines_value") or {}).items():
            for name, val, node in facts.defines:
                if name == s and re.match(rx, val):
                    emit(r, node, s)
        if facts.lang == "cpp":
            for c in m.get("cxx_calls", []) or []:
                for node, _, line in call_sites(c):
                    if line is None:
                        emit(r, node, c)
        for mac in m.get("ppcond_macros", []) or []:
            rx = re.compile(rf"\b{re.escape(mac)}\b")
            for cn in facts.conds:
                c = cn.child_by_field_name("condition") or cn.child_by_field_name("name")
                if c is not None and rx.search(_txt(c)):
                    emit(r, cn, mac)
        sab = m.get("stack_array_bytes")
        if sab:
            for nbytes, node in facts.arrays:
                if nbytes >= sab["warning"]:
                    sev = "error" if nbytes >= sab.get("error", 1 << 62) else "warning"
                    emit(r, node, _kib(nbytes), severity=sev)
        if m.get("vla"):
            for node in facts.vlas:
                emit(r, node, _txt(node)[:60])
        sl = m.get("sleep_in_loop")
        if sl:
            for c in sl:
                for node, _, line in call_sites(c):
                    if id(node) in facts.loop_calls:
                        emit(r, node, c)
        if m.get("oslist"):
            platform_list_findings(r, m["oslist"], facts, emit)
        apply_extra(r, m, facts, emit, call_sites, ident_sites, project_defines)
    return em.out


def _kib(n: int) -> str:
    return f"{n // 1024} KiB" if n < 1 << 20 else f"{n / (1 << 20):.1f} MiB"


def apply_build_rules(rules: list[Rule], path: str, name: str, text: str) -> list[Finding]:
    out = []
    lines = text.splitlines()
    for r in rules:
        br = (r.match or {}).get("build_regex")
        if br and _match_glob(name, br["files"]):
            ex = re.compile(br["exclude"], re.I) if br.get("exclude") else None
            for pat in br["patterns"]:
                rx = re.compile(pat, re.M)
                for i, ln in enumerate(lines, 1):
                    mm = rx.search(ln)
                    if mm and not (ex and ex.search(ln)):
                        sym = mm.group(0).strip()
                        out.append(Finding(rule=r.id, severity=r.severity, path=path, line=i, column=mm.start() + 1,
                                           end_line=i, snippet=ln.strip()[:200],
                                           message=r.message.replace("{symbol}", sym),
                                           symbol=sym, confidence=r.confidence, fix=fix_text(r, sym)))
        fl = (r.match or {}).get("file_lacks")
        if fl and _match_glob(name, fl["files"]) and not re.search(fl["pattern"], text):
            out.append(Finding(rule=r.id, severity=r.severity, path=path, line=1, column=1, end_line=1,
                               snippet=lines[0][:200] if lines else "", message=r.message.replace("{symbol}", name),
                               symbol=name, confidence=r.confidence, fix=fix_text(r, name)))
    return out


def _project_defines(root: Path) -> set[str]:
    out: set[str] = set()
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS and not d.startswith(".")]
        for fn in filenames:
            p = Path(dirpath) / fn
            if _lang_of(p):
                try:
                    if p.stat().st_size <= MAX_BYTES:
                        out |= defined_in(p.read_bytes())
                except OSError:
                    pass
    return out


def scan(root: str | Path, rules: list[Rule], max_files: int = 20000, config: Config | None = None,
         file_configs: dict | None = None) -> ScanResult:
    """config: macros applied to every file (scan --qnx-macros/-D/--config-header);
    file_configs: rel path -> Config, what qcc really defined for that file (verify)."""
    root = Path(root)
    pdefs = _project_defines(root)
    for c in [config, *(file_configs or {}).values()]:
        if c is not None:
            c.project_defines = pdefs
    res = ScanResult(root=str(root), configured=config is not None or bool(file_configs))
    c_findings: list[Finding] = []
    build_text: list[str] = []
    gnulib = _gnulib_dirs(root)
    link_rules = [r for r in rules if (r.match or {}).get("project_link")]
    first_call: dict[str, tuple] = {}
    project_incs = ProjectIncludes(root, max_files)
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS and not d.startswith("."))
        for fn in sorted(filenames):
            p = Path(dirpath) / fn
            rel = p.relative_to(root).as_posix()
            lang = _lang_of(p)
            is_build = _match_glob(fn, BUILD_GLOBS)
            if not lang and not is_build:
                continue
            if res.files_scanned >= max_files:
                res.skipped.append((rel, "file limit"))
                continue
            why = _skip_file(rel, gnulib, p) if lang else (
                "generated by libtool/aclocal" if fn in GENERATED_M4 else None)
            if why:
                res.skipped.append((rel, why))
                continue
            try:
                if p.stat().st_size > MAX_BYTES:
                    res.skipped.append((rel, "too large"))
                    continue
                src = p.read_bytes()
            except OSError as e:
                res.skipped.append((rel, str(e)))
                continue
            if lang and is_data_table(src):
                res.skipped.append((rel, "generated data table"))
                continue
            res.files_scanned += 1
            if lang:
                res.c_files += 1
                tree = _PARSERS[lang].parse(src)
                with using_config((file_configs or {}).get(rel, config)):
                    facts = collect(tree, lang, rel)
                    facts.included |= project_incs.reach(rel)
                    c_findings += apply_c_rules(rules, facts, src, res.suppressed, pdefs)
                    for r in link_rules:
                        if r.id in first_call and (not TEST_PATH.search(first_call[r.id][0]) or TEST_PATH.search(rel)):
                            continue   # anchor on product code rather than a test or example when there is one
                        pl = r.match["project_link"]
                        want = set(pl["calls"])
                        if set(pl.get("generic_needs_include") or []) & facts.included:
                            want |= set(pl.get("generic_calls") or [])
                        for name, node, _, line in facts.calls:
                            if name in want and line is None and guard_of(node).live != 0:
                                ln = node.start_point[0] + 1
                                snip = src.splitlines()[ln - 1].decode(errors="replace").strip()[:200]
                                first_call[r.id] = (rel, ln, name, snip)
                                break
            if is_build:
                res.build_files += 1
                text = src.decode(errors="replace")
                if fn != "configure":   # generated: carries other platforms' -lsocket probes
                    build_text.append(text)
                res.findings += apply_build_rules(rules, rel, fn, text)
    res.findings += c_findings
    # project-level: calls that need an extra QNX library the build never links
    alltext = "\n".join(build_text)
    for r in link_rules:
        lib = r.match["project_link"]["library"]
        if links_library(alltext, lib) or r.id not in first_call:
            continue
        path, line, sym, snip = first_call[r.id]
        res.findings.append(Finding(rule=r.id, severity=r.severity, path=path, line=line, column=1,
                                    end_line=line, snippet=snip, message=r.message.replace("{symbol}", sym),
                                    symbol=sym, confidence=r.confidence, fix=fix_text(r, sym)))
    res.findings.sort(key=lambda f: (f.path, f.line, f.rule))
    # one finding per (path, line, rule, symbol)
    seen, uniq = set(), []
    for f in res.findings:
        if f.key() not in seen:
            seen.add(f.key())
            uniq.append(f)
    res.findings = uniq
    return res


def effort(findings: list[Finding], rules: list[Rule]) -> dict:
    """Porting points: setup once per fired rule + per_file per affected file."""
    by = {r.id: r for r in rules}
    files: dict[str, set] = {}
    for f in findings:
        if f.feature_guarded:
            continue
        files.setdefault(f.rule, set()).add(f.path)
    per_rule = {rid: by[rid].effort_setup + by[rid].effort_per_file * len(fs) for rid, fs in files.items()}
    return {"points": round(sum(per_rule.values()), 1), "rules_fired": len(per_rule),
            "per_rule": {k: round(v, 1) for k, v in sorted(per_rule.items())}}
