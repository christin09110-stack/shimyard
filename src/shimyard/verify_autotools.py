"""autotools for `shimyard verify`: ./configure for QNX, then the compile lines from `make -n`.

Release tarballs ship a generated `configure`; git checkouts that have only configure.ac need
autoreconf, which verify does not run (it leaves the project tree untouched; the build is out
of tree in the work directory). The QNX configure uses the SDK's x86_64-pc-nto-qnx8.0.0-gcc
driver with --host, as qnx-ports' autotools builds do.
`make -n -w -k all-am` in each directory the build really enters prints its compile commands (automake
recurses with --no-print-directory, so one top-level `make -n` cannot say where each ran); then a
real `make -k` creates generated headers. Only directories reached through the evaluated SUBDIRS
count: configure writes a Makefile for tests/ and examples/ even when `if WITH_TESTS` leaves them
out, and compiling those (with test dependencies the host may lack) is not the project's build.
Each command that runs the configured compiler with -c on a C/C++ file becomes a
compile_commands.json entry.
"""
from __future__ import annotations

import json
import os
import re
import shlex
import shutil
from pathlib import Path

from .sdk import TOOL, TRIPLET  # noqa: E402  (per SHIMYARD_ARCH)
_ENTER = re.compile(r"make(?:\[\d+\])?: Entering directory [`'](.+)'")
_LEAVE = re.compile(r"make(?:\[\d+\])?: Leaving directory")
_TESTF = re.compile(r"`test -f '([^']+)' \|\| echo '([^']*)'`(\S+)")
SRC = re.compile(r"\.(c|cc|cpp|cxx|C)$")
_SEP = {"&&", "||", ";", "|", "then", "fi", "do", "done"}
CONF_ERR = re.compile(r"^configure: error: (?P<msg>.+)$")


def _commands(text: str):
    """(cwd, command) for each shell command `make -n -w` printed."""
    cwd: list[str] = []
    joined = text.replace("\\\n", " ")
    for ln in joined.splitlines():
        m = _ENTER.search(ln)
        if m:
            cwd.append(m.group(1))
            continue
        if _LEAVE.search(ln):
            if cwd:
                cwd.pop()
            continue
        if cwd:
            yield cwd[-1], ln


def compile_entries(make_out: str, compilers: set[str]) -> list[dict]:
    out = []
    for cwd, ln in _commands(make_out):
        ln = _TESTF.sub(lambda m: m.group(1) if (Path(cwd) / m.group(1)).exists() else m.group(2) + m.group(3), ln)
        try:
            # `depbase=...;\` glues `x.o;` to the compiler word; split it off (not inside -D values)
            toks = [t for tok in shlex.split(ln, posix=True)
                    for t in (re.split(r"(;)", tok) if not tok.startswith("-") else [tok]) if t]
        except ValueError:
            continue
        for i, t in enumerate(toks):
            if Path(t).name not in compilers:
                continue
            args = [t]
            for a in toks[i + 1:]:
                if a in _SEP:
                    break
                args.append(a.rstrip(";"))
            srcs = [a for a in args[1:] if SRC.search(a) and not a.startswith("-")]
            if "-c" in args and srcs:
                out.append({"directory": cwd, "arguments": args, "file": srcs[-1]})
            break
    return out


_PRINT_SUBDIRS = "shimyard-print-subdirs:\n\t@echo $(SUBDIRS)\n"


def built_dirs(build: Path, env: dict, run) -> list[Path]:
    """Directories `make all` recurses into, from the top: each Makefile's own evaluated SUBDIRS."""
    helper = build / ".shimyard-subdirs.mk"
    helper.write_text(_PRINT_SUBDIRS)
    out, todo, seen = [], [build], set()
    while todo:
        d = todo.pop(0).resolve()
        if d in seen or not (d / "Makefile").is_file():
            continue
        seen.add(d)
        out.append(d)
        txt = run(["make", "-s", "-f", "Makefile", "-f", str(helper), "shimyard-print-subdirs"],
                  env, [], cwd=d, keep_log=False)
        last = txt.strip().splitlines()[-1] if txt.strip() else ""
        todo += [d / s for s in last.split() if s != "." and "make" not in s]
    helper.unlink()
    return out


def autotools(root: Path, sdk, build: Path, extra: list[str], log: list, qnx: bool, run) -> tuple[Path | None, str]:
    """Configure out of tree in `build`; write compile_commands.json there from `make -n`."""
    conf = root / "configure"
    if not conf.is_file():
        log.append("configure.ac but no generated configure (verify does not run autoreconf)")
        return None, ""
    build.mkdir(parents=True, exist_ok=True)
    if qnx:
        bindir = sdk.host / "usr/bin"
        cc, cxx = str(bindir / f"{TRIPLET}-gcc"), str(bindir / f"{TRIPLET}-g++")
        cmd = [str(conf), f"--host={TRIPLET}", f"CC={cc}", f"CXX={cxx}", f"AR={bindir / (TOOL + '-ar')}",
               f"RANLIB={bindir / (TOOL + '-ranlib')}", *extra]
        env = sdk.env
    else:
        cc, cxx = shutil.which("gcc") or "gcc", shutil.which("g++") or "g++"
        cmd = [str(conf), f"CC={cc}", f"CXX={cxx}", *extra]
        env = dict(os.environ)
    out = run(cmd, env, log, cwd=build)
    if not (build / "Makefile").is_file():
        return None, out
    # the compile lines first (after a real build nothing is out of date, and -B would try to
    # regenerate aclocal.m4/configure with tools this host may not have); then a real make, so
    # generated headers (gnulib's lib/*.h from *.in.h, BUILT_SOURCES) exist for the per-unit compiles
    # automake recurses with --no-print-directory, so -w alone does not say where a sub-make ran:
    # ask each directory's Makefile for its own targets (all-am does not recurse)
    names, entries, seen = {Path(cc).name, Path(cxx).name}, [], set()
    for d in built_dirs(build, env, run):
        made = run(["make", "-n", "-w", "-k", "all-am"], env, log, cwd=d, keep_log=False)
        if "No rule to make target 'all-am'" in made:
            made = run(["make", "-n", "-w", "-k"], env, log, cwd=d, keep_log=False)
        for e in compile_entries(made, names):
            src = (Path(e["directory"]) / e["file"]).resolve()
            if src not in seen:
                seen.add(src)
                entries.append(e)
    run(["make", "-k", "-j4"], env, log, cwd=build, keep_log=False)
    if not entries:
        log.append("make -n printed no compile commands")
        return None, out
    db = build / "compile_commands.json"
    db.write_text(json.dumps(entries, indent=1))
    return db, out


def autotools_errors(out: str, root: Path) -> list[dict]:
    """`configure: error:` lines, located in configure.ac when the message text is found there."""
    errs = []
    ac = root / "configure.ac"
    if not ac.is_file():
        ac = root / "configure.in"
    src = ac.read_text(errors="replace").splitlines() if ac.is_file() else []
    for ln in out.splitlines():
        m = CONF_ERR.match(ln.strip())
        if not m:
            continue
        msg = m.group("msg").strip()
        key = msg[:40]
        line = next((i for i, s in enumerate(src, 1) if key and key in s), 0)
        errs.append({"path": ac.name if src else "configure", "line": line, "message": msg})
    return errs
