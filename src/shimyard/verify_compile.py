"""Compile each unit with qcc and with the host gcc, and keep what only QNX rejects.

Compiler truth for `shimyard verify`:
  compile items  errors qcc reports at a project line where the host compiler, given the same
                 flags, reports none. A missing header stops gcc at the first one, so each missing
                 header is recorded, replaced by an empty stub and the file compiled again (up to
                 MAX_STUBS times): the errors behind it show up too. An error about a name that the
                 host's copy of a stubbed header provides is a cascade of that missing header.
                 A missing header that the host gets from a third-party package (dpkg owner other
                 than libc, kernel headers or the compiler) is a dependency, not a QNX difference.
  link items     for files qcc compiles, the undefined symbols no project object defines and the
                 default QNX libraries (libc, libm, the C++ runtime) do not export, but host glibc
                 does: either another SDK library has them (needs -lX) or none does (missing).
Implicit function declarations are errors for both compilers (-Werror=implicit-function-declaration),
as they are by default in gcc 14 and later.
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import tempfile
from functools import lru_cache
from dataclasses import dataclass, field
from pathlib import Path

from .sdk import TARGETS, VERIFY_ARCH, nm_defined

MAX_STUBS = 12
DIAG = re.compile(r"^(?P<path>[^:\s][^:]*):(?P<line>\d+):(?:\d+:)?\s*(?P<sev>fatal error|error|warning|note):\s*(?P<msg>.*)$")
INCL = re.compile(r"^(?:In file included from|\s+from)\s+(?P<path>[^:]+):(?P<line>\d+)[:,]")
MISSING = re.compile(r"^(?P<hdr>\S+): No such file or directory")
QUOTED = re.compile(r"['‘`]([^'’`]+)['’`]")
DEFAULT_LIBS = ("libc.", "libm.", "libgcc", "libc++", "libcxa", "libsupc++", "libstdc++")
HOST_LIBS = ("libc.so.6", "libm.so.6", "libresolv.so.2")


@dataclass
class Diag:
    path: str              # relative to the project root
    line: int
    severity: str
    message: str
    symbol: str = ""
    kind: str = "compile"  # compile, header, link-needs-lib, link-missing
    libs: list = field(default_factory=list)
    unit: str = ""         # the file that was being compiled
    via: list = field(default_factory=list)    # project [path, line] include chain to this file
    cascade_of: str = ""   # the stubbed missing header this error follows from ("?" if unknown)
    cleared: bool = False  # recompiling with -D_QNX_SOURCE removes it (verify_probe)
    folded_into: str = ""  # knock-on of this missing header (verify_cascade)

    @property
    def cascade(self) -> bool:
        return bool(self.cascade_of)

    def key(self) -> tuple:
        return (self.path, self.symbol or self.line, self.kind)


@dataclass
class UnitResult:
    source: str
    qcc_ok: bool = False
    host_ok: bool = False
    qcc_errors: list = field(default_factory=list)
    host_lines: set = field(default_factory=set)
    deps: list = field(default_factory=list)   # project files the unit includes
    obj: str = ""
    macros: str = ""   # qcc -E -dM for the unit: what QNX really defines in it
    host_baseline: str = "QNX flags"   # or "host configure" (see run_unit)


def symbol_of(msg: str) -> str:
    m = MISSING.match(msg)
    if m:
        return m.group("hdr")
    q = QUOTED.search(msg)
    if not q:
        return ""
    s = q.group(1)
    for pre in ("struct ", "union ", "enum "):
        if s.startswith(pre):
            s = s[len(pre):]
    return s.strip()


def parse_diags(text: str, cwd: Path, root: Path) -> list[Diag]:
    """gcc diagnostics -> Diag, located in the project (errors in SDK headers move to the include line)."""
    out, chain = [], []
    for ln in text.splitlines():
        m = INCL.match(ln)
        if m:
            chain.append((m.group("path"), int(m.group("line"))))
            continue
        m = DIAG.match(ln)
        if not m:
            if not ln.startswith(" "):
                chain = []
            continue
        sev = m.group("sev")
        if sev == "note":
            continue
        rel, line = _in_root(m.group("path"), cwd, root), int(m.group("line"))
        via = [[r, int(l)] for p, l in chain if (r := _in_root(p, cwd, root)) is not None]
        if rel is None and via:
            rel, line = via.pop(0)
        chain = []
        if rel is None:
            continue
        msg = m.group("msg").strip()
        kind = "header" if sev == "fatal error" and MISSING.match(msg) else "compile"
        out.append(Diag(path=rel, line=line, severity="error" if "error" in sev else sev,
                        message=msg, symbol=symbol_of(msg), kind=kind, via=via))
    return out


DRIVER = re.compile(r"^(?:cc|qcc|q\+\+|gcc|g\+\+|[\w.-]+-gcc|[\w.-]+-g\+\+): (?:error[: ]\s*)?(?P<msg>.+)$")


def driver_errors(text: str, unit, root: Path) -> list[Diag]:
    """A failed compile with no file:line diagnostic (the driver refused an option, or crashed):
    one error on the unit itself, so the failure is reported instead of vanishing."""
    path = _in_root(str(unit.source), unit.cwd, root) or ""
    msgs = [m.group("msg").strip() for ln in text.splitlines() if (m := DRIVER.match(ln.strip()))
            and "warning" not in ln]
    msg = msgs[0] if msgs else (text.strip().splitlines() or ["compiler failed with no message"])[-1]
    return [Diag(path=path, line=0, severity="error", message=f"compiler driver: {msg[:200]}", kind="driver")]


def _in_root(p: str, cwd: Path, root: Path) -> str | None:
    try:
        return (cwd / p).resolve().relative_to(root).as_posix()
    except (ValueError, OSError):
        return None


def _macros(cmd_base, stub_flag, stub, unit, env) -> str:
    """`-E -dM`: every macro the unit defines on this compiler, with the same stubs."""
    try:
        # qcc hands -Wc options to the compiler proper, which -E does not run: use -Wp for the stubs
        flag = stub_flag.replace("-Wc,", "-Wp,").format(stub)
        r = subprocess.run([*cmd_base, *unit.flags, flag, "-E", "-dM", str(unit.source)],
                           capture_output=True, text=True, cwd=unit.cwd, timeout=300, env={**env, "LC_ALL": "C"})
        return r.stdout
    except (OSError, subprocess.TimeoutExpired):
        return ""


def _compile(cmd_base: list[str], stub_flag: str, unit, root: Path, env: dict, extra: list[str],
             want_macros: bool = False):
    """Compile, stubbing missing headers. Returns (ok, errors, macros text or '')."""
    errors = []
    with tempfile.TemporaryDirectory(prefix="shimyard-stub-") as stub:
        stubbed = []
        for _ in range(MAX_STUBS + 1):
            cmd = [*cmd_base, *unit.flags, *extra, stub_flag.format(stub), str(unit.source)]
            try:
                r = subprocess.run(cmd, capture_output=True, text=True, cwd=unit.cwd, timeout=300,
                                   env={**env, "LC_ALL": "C"})
            except (OSError, subprocess.TimeoutExpired) as e:
                errors.append(Diag(path=_in_root(str(unit.source), unit.cwd, root) or "", line=0,
                                   severity="error", message=f"compiler did not run: {e}"))
                return False, errors, ""
            found = [d for d in parse_diags(r.stdout + r.stderr, unit.cwd, root) if d.severity == "error"]
            out = r.stdout + r.stderr
            if r.returncode != 0 and not found and not errors and not re.search(r": (fatal )?error:", out):
                # no diagnostic anywhere (not even in a header outside the project): the driver itself
                found = driver_errors(out, unit, root)
            new_hdr, seen = None, {e.key() for e in errors}
            for d in found:
                if d.kind == "header":
                    target = Path(stub) / d.symbol
                    if not target.exists() and ".." not in d.symbol:
                        new_hdr = target
                if d.key() not in seen:
                    seen.add(d.key())
                    errors.append(d)
            if new_hdr is None:
                for e in errors:
                    if e.kind != "header" and stubbed:
                        e.cascade_of = next((h for h in stubbed if e.symbol and e.symbol in host_names(h)),
                                            "" if e.symbol else "?")
                dm = _macros(cmd_base, stub_flag, stub, unit, env) if want_macros else ""
                return r.returncode == 0 and not stubbed, errors, dm
            new_hdr.parent.mkdir(parents=True, exist_ok=True)
            new_hdr.write_text("/* shimyard verify: stub for a header the compiler could not find */\n")
            stubbed.append(new_hdr.relative_to(stub).as_posix())
            errors = [e for e in errors if e.kind == "header"]  # recompile: keep only the header misses
        return False, errors, (_macros(cmd_base, stub_flag, stub, unit, env) if want_macros else "")


@lru_cache(maxsize=None)
def host_names(header: str) -> frozenset:
    """Identifiers the host's version of a header provides (after preprocessing): an error about one
    of them in a unit where qcc lacked that header is a consequence of the missing header."""
    try:
        r = subprocess.run(["gcc", "-E", "-dD", "-x", "c", "-"], input=f"#include <{header}>\n",
                           capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        return frozenset()
    return frozenset(re.findall(r"[A-Za-z_]\w*", r.stdout)) if r.returncode == 0 else frozenset()


def _deps(text: str, cwd: Path, root: Path) -> list[str]:
    toks = text.replace("\\\n", " ").split(":", 1)[-1].split()
    return sorted({r for t in toks if (r := _in_root(t, cwd, root)) is not None})


INC_OPTS = ("-isystem", "-idirafter", "-iquote", "-I")


def strip_includes(flags: list[str], drop) -> list[str]:
    """Remove include-directory options whose directory satisfies drop(dir)."""
    out, i = [], 0
    while i < len(flags):
        f = flags[i]
        opt = next((o for o in INC_OPTS if f.startswith(o)), None)
        if opt:
            d = f[len(opt):] or (flags[i + 1] if i + 1 < len(flags) else "")
            step = 1 if f[len(opt):] else 2
            if not drop(d.rstrip("/")):
                out += flags[i:i + step]
            i += step
            continue
        out.append(f)
        i += 1
    return out


def qcc_flag(f: str, lang: str) -> str:
    """A gcc-driver flag as qcc spells it (gcc's -ansi is -std=c90 for C, -std=c++98 for C++)."""
    if f.startswith("--std="):
        return f[1:]
    if f == "-ansi":
        return "-std=c++98" if lang == "c++" else "-std=c90"
    return f


def host_flags(flags: list[str], sdk_base: str) -> list[str]:
    """The unit's flags for the host compiler: no qcc-only options, no include dirs inside the SDK."""
    flags = strip_includes(flags, lambda d: d.startswith(sdk_base))
    return [f for f in flags if not f.startswith(("-Wc,", "-Wl,", "-Wp,", "-V", "-EL", "-Y"))]


def run_unit(unit, sdk, root: Path, objdir: Path, host_cc: dict, host_unit=None) -> UnitResult:
    """host_unit: the same file as the host-configured build compiles it. Used as the baseline when
    the host compiler fails with the QNX build's flags (a QNX config.h that leaves out <pty.h>
    makes gcc fail exactly where qcc fails, which would hide the QNX problem)."""
    rel = _in_root(str(unit.source), unit.cwd, root) or str(unit.source)
    res = UnitResult(source=rel)
    variant = TARGETS[VERIFY_ARCH] + ("_cxx" if unit.lang == "c++" else "")
    implicit = ["-Werror=implicit-function-declaration"] if unit.lang == "c" else []
    obj = objdir / (rel.replace("/", "__") + ".o")
    # the SDK's usr/include is already qcc's system directory; naming it again with -I (CMake does,
    # for packages found in the SDK such as OpenSSL) puts it before libc++'s headers and breaks <cstdlib>
    qflags = strip_includes(unit.flags, lambda d: d == str(sdk.include))
    # the gcc driver an autotools/Meson build used accepts --std=c89 and -ansi; qcc takes only -std=
    # and stops with "cc: -ansi no longer supported" (no diagnostic, so nothing would be reported)
    qflags = [qcc_flag(f, unit.lang) for f in qflags]
    qunit = type(unit)(source=unit.source, cwd=unit.cwd, lang=unit.lang, flags=qflags)
    res.qcc_ok, res.qcc_errors, res.macros = _compile(
        [sdk.qcc, f"-V{variant}"], "-Wc,-idirafter,{}", qunit, root, sdk.env,
        ["-c", "-o", str(obj), "-fdiagnostics-plain-output", *implicit], want_macros=True)
    if res.qcc_ok and obj.is_file():
        res.obj = str(obj)
    # project headers the unit includes; -MG keeps going past headers that are missing
    try:
        d = subprocess.run([sdk.qcc, f"-V{variant}", *qflags, "-E", "-Wp,-MM,-MG", str(unit.source)],
                           capture_output=True, text=True, cwd=unit.cwd, env=sdk.env, timeout=120)
        res.deps = _deps(d.stdout, unit.cwd, root)
    except (OSError, subprocess.TimeoutExpired):
        pass
    host = host_cc["c++" if unit.lang == "c++" else "c"]
    hflags = host_flags(unit.flags, str(sdk.base))
    std = [] if unit.lang == "c++" or any(f.startswith("-std=") for f in hflags) else ["-std=gnu17"]
    hunit = type(unit)(source=unit.source, cwd=unit.cwd, lang=unit.lang, flags=hflags)
    res.host_ok, herr, _ = _compile([host], "-idirafter{}", hunit, root, os.environ.copy(),
                                    ["-fsyntax-only", "-fdiagnostics-plain-output", *std, *implicit])
    if not res.host_ok and host_unit is not None:
        own = type(unit)(source=host_unit.source, cwd=host_unit.cwd, lang=host_unit.lang,
                         flags=[f for f in host_unit.flags if not f.startswith("-Werror")])
        ok2, herr2, _ = _compile([host], "-idirafter{}", own, root, os.environ.copy(),
                                 ["-fsyntax-only", "-fdiagnostics-plain-output", *std, *implicit])
        if ok2 or len(herr2) < len(herr):
            res.host_ok, herr, res.host_baseline = ok2, herr2, "host configure"
    res.host_lines = {(d.path, d.line, d.symbol) for d in herr}
    for d in res.qcc_errors:
        d.unit = rel
    return res


def qnx_only(results: list[UnitResult]) -> list[Diag]:
    """qcc errors at lines the host compiler accepted, one per (file, symbol or line, kind).
    A header error seen from several units keeps every unit's include chain (all those #include
    lines lead to it); it counts as a cascade only if it is one in every unit."""
    out: dict[tuple, Diag] = {}
    for r in results:
        for d in r.qcc_errors:
            if not d.path or (d.path, d.line, d.symbol) in r.host_lines or (d.path, d.line, "") in r.host_lines:
                continue
            first = out.setdefault(d.key(), d)
            if first is not d:
                first.via += [v for v in d.via if v not in first.via]
                if not d.cascade:
                    first.cascade_of = ""
    return list(out.values())


SYSTEM_PKGS = ("libc6-dev", "linux-libc-dev", "libgcc", "libstdc++", "gcc", "libc++", "libcrypt-dev")


@lru_cache(maxsize=None)
def dependency_pkg(header: str) -> str:
    """The host package that provides a header if it is a third-party library ('' for libc,
    kernel and compiler headers, or when the host has no such header or no dpkg)."""
    r = subprocess.run(["gcc", "-E", "-M", "-x", "c", "-"], input=f"#include <{header}>\n",
                       capture_output=True, text=True)
    if r.returncode != 0 or not shutil.which("dpkg"):
        return ""
    paths = [t for t in r.stdout.replace("\\\n", " ").split() if t.endswith(header)]
    if not paths:
        return ""
    o = subprocess.run(["dpkg", "-S", os.path.realpath(paths[0])], capture_output=True, text=True)
    pkg = o.stdout.split(":")[0].strip() if o.returncode == 0 else ""
    return "" if not pkg or pkg.startswith(SYSTEM_PKGS) else pkg


def split_dependencies(items: list[Diag]) -> tuple[list[Diag], list[Diag]]:
    """(QNX differences, third-party dependencies the SDK lacks, with their cascades)."""
    deps = {d.symbol for d in items if d.kind == "header" and dependency_pkg(d.symbol)}
    keep = [d for d in items if not (d.kind == "header" and d.symbol in deps) and d.cascade_of not in deps]
    return keep, [d for d in items if d.kind == "header" and d.symbol in deps]


def host_exports() -> set[str]:
    out = set()
    for lib in HOST_LIBS:
        p = subprocess.run(["gcc", f"-print-file-name={lib}"], capture_output=True, text=True).stdout.strip()
        if p and os.path.isfile(p):
            r = subprocess.run(["nm", "-D", "--defined-only", p], capture_output=True, text=True)
            out |= nm_defined(r.stdout)
    return out


def link_items(results: list[UnitResult], sdk, root: Path, exports: dict, host: set[str]) -> list[Diag]:
    objs = [r for r in results if r.obj]
    defined, undefined = set(), {}
    for r in objs:
        d = subprocess.run([sdk.nm(), "--defined-only", r.obj], capture_output=True, text=True, env=sdk.env)
        defined |= nm_defined(d.stdout)
        u = subprocess.run([sdk.nm(), "-u", r.obj], capture_output=True, text=True, env=sdk.env)
        for ln in u.stdout.split("\n"):
            parts = ln.split()
            if parts:
                undefined.setdefault(parts[-1].split("@")[0], []).append(r.source)
    out = []
    for sym, users in sorted(undefined.items()):
        libs = exports.get(sym, [])
        if sym in defined or any(lib.startswith(DEFAULT_LIBS) for lib in libs) or sym not in host:
            continue
        kind = "link-needs-lib" if libs else "link-missing"
        msg = (f"undefined reference to '{sym}': on QNX 8.0 it is in {', '.join(libs)}, not libc" if libs
               else f"undefined reference to '{sym}': no QNX 8.0 library exports it")
        for src in sorted(set(users)):
            out.append(Diag(path=src, line=_first_use(root / src, sym), severity="error", message=msg,
                            symbol=sym, kind=kind, libs=libs, unit=src))
    return out


def _first_use(path: Path, sym: str) -> int:
    try:
        rx = re.compile(rf"\b{re.escape(sym)}\s*\(")
        for i, ln in enumerate(path.read_text(errors="replace").splitlines(), 1):
            if rx.search(ln):
                return i
    except OSError:
        pass
    return 0
