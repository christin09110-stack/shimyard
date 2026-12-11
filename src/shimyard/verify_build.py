"""Find out how each source file of a project is compiled, so `shimyard verify` can compile it with qcc.

In order of preference:
  1. the project's own compile_commands.json (root or build/),
  2. its build system configured for QNX: CMake with CMAKE_SYSTEM_NAME=QNX and qcc/q++ as the
     compilers, or Meson with a QNX cross file. Configure-time checks then run against the SDK,
     so generated config headers describe QNX, not the host. If that configure fails, its
     errors are kept as findings of their own and the build system is configured for the host
     instead, only to learn include paths and generated headers (the compiles still use qcc),
  3. every C/C++ file on its own, with -I for the root and each directory that holds headers.
Only the configure step of the build system runs; the compiles themselves are done per file by
verify_compile so that every file's diagnostics are collected.
"""
from __future__ import annotations

import json
import os
import re
import shlex
import shutil
import subprocess
from dataclasses import dataclass, field
from pathlib import Path

from .sdk import CPU, TARGETS, TOOL, VERIFY_ARCH
from .files import SKIP_DIRS
from .verify_autotools import autotools, autotools_errors

C_EXT = {".c"}
CXX_EXT = {".cc", ".cpp", ".cxx", ".C", ".c++"}
# flags that name outputs, dependency files, the driver variant or turn warnings into errors:
# verify adds its own, and -Werror would make the two compilers disagree on harmless warnings
DROP_WITH_ARG = {"-o", "-MF", "-MT", "-MQ", "-V", "-arch"}
DROP_PREFIX = ("-Werror", "-fdiagnostics", "-MD", "-MMD", "-Wp,-MD", "-Wp,-MMD", "-V", "-fsanitize")
DROP_EXACT = {"-c", "-pipe", "-M", "-MM", "-MP", "-MG", "-S", "-E"}


@dataclass
class Unit:
    source: Path           # absolute
    cwd: Path
    lang: str              # "c" or "c++"
    flags: list = field(default_factory=list)


def lang_of(path: Path, compiler: str = "") -> str | None:
    if path.suffix in CXX_EXT or "++" in Path(compiler).name:
        return "c++" if path.suffix in C_EXT | CXX_EXT else None
    return "c" if path.suffix in C_EXT else None


def parse_entry(e: dict) -> Unit | None:
    """One compile_commands.json entry -> Unit (compiler, outputs and -Werror removed)."""
    args = e.get("arguments") or shlex.split(e.get("command", ""))
    while args and Path(args[0]).name in ("ccache", "sccache", "distcc", "icecc"):
        args = args[1:]  # compiler launchers: the compiler is the next word
    if not args:
        return None
    cwd = Path(e.get("directory", "."))
    src = Path(e["file"])
    src = src if src.is_absolute() else (cwd / src)
    lang = lang_of(src, args[0])
    if lang is None:
        return None
    flags, skip = [], False
    for a in args[1:]:
        if skip:
            skip = False
            continue
        if a in DROP_WITH_ARG:
            skip = True
            continue
        if a in DROP_EXACT or a.startswith(DROP_PREFIX) or a == e["file"] or Path(a) == src:
            continue
        flags.append(a)
    return Unit(source=src.resolve(), cwd=cwd, lang=lang, flags=flags)


def from_compile_db(db: Path, root: Path) -> list[Unit]:
    units, seen = [], set()
    for e in json.loads(db.read_text()):
        u = parse_entry(e)
        if u is None or u.source in seen:
            continue
        try:
            u.source.relative_to(root)
        except ValueError:
            continue  # generated or third-party file outside the project tree
        seen.add(u.source)
        units.append(u)
    return units


MESON_ERR = re.compile(r"^(?P<path>[^\s:][^:]*):(?P<line>\d+):\d+: ERROR: (?P<msg>.+)$")
CMAKE_ERR = re.compile(r"^CMake Error at (?P<path>[^:()]+):(?P<line>\d+)")


def _run(cmd: list[str], env: dict, log: list, timeout: int = 900, cwd: Path | None = None,
         keep_log: bool = True) -> str:
    log.append("$ " + " ".join(shlex.quote(c) for c in cmd))
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=timeout, cwd=cwd)
    except (OSError, subprocess.TimeoutExpired) as e:
        log.append(f"failed: {e}")
        return ""
    out = r.stdout + r.stderr
    if keep_log:
        log.extend(out.strip().splitlines()[-15:])
    return out


def configure_errors(out: str, cwd: Path, root: Path) -> list[dict]:
    """Errors the QNX configure step reported in the project's build files."""
    errs, lines = [], out.splitlines()
    for i, ln in enumerate(lines):
        m = MESON_ERR.match(ln) or CMAKE_ERR.match(ln)
        if not m:
            continue
        msg = m.groupdict().get("msg") or " ".join(x.strip() for x in lines[i + 1:i + 4] if x.strip())
        p = Path(m.group("path"))
        for base in (cwd, root, Path.cwd()):
            try:
                rel = ((base / p) if not p.is_absolute() else p).resolve().relative_to(root).as_posix()
                break
            except ValueError:
                rel = None
        if rel:
            errs.append({"path": rel, "line": int(m.group("line")), "message": msg.strip()})
    return errs


# modelled on the qnx.nto.toolchain.cmake files in qnx-ports/build-files: projects test `if(QNX)`,
# which CMake itself does not set (it sets QNXNTO). Libraries and headers come from the SDK only.
CMAKE_TOOLCHAIN = """set(QNX TRUE)
set(CMAKE_SYSTEM_NAME QNX)
set(CMAKE_SYSTEM_PROCESSOR {cpu})
set(CMAKE_C_COMPILER {host}/usr/bin/qcc)
set(CMAKE_CXX_COMPILER {host}/usr/bin/q++)
set(CMAKE_C_COMPILER_TARGET {variant})
set(CMAKE_CXX_COMPILER_TARGET {variant}_cxx)
set(CMAKE_FIND_ROOT_PATH {target} {target}/{arch})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
# the SDK's usr/include is qcc's own system directory: never pass it again as -isystem, which
# would put it ahead of libc++'s wrappers (<cstdlib> then fails)
list(APPEND CMAKE_C_IMPLICIT_INCLUDE_DIRECTORIES {target}/usr/include)
list(APPEND CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES {target}/usr/include)
"""


def cmake(root: Path, sdk, build: Path, extra: list[str], log: list, qnx: bool) -> tuple[Path | None, str]:
    if not shutil.which("cmake"):
        log.append("cmake not on PATH")
        return None, ""
    # CMake 4 refuses cmake_minimum_required(VERSION < 3.5) (rtl_433, many older projects): a host-tool
    # difference, not a QNX one, so allow the old policies on both sides
    cmd = ["cmake", "-S", str(root), "-B", str(build), "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
           "-DCMAKE_POLICY_VERSION_MINIMUM=3.5", *extra]
    if qnx:
        tc = build.parent / "qnx-x86_64.toolchain.cmake"
        tc.write_text(CMAKE_TOOLCHAIN.format(host=sdk.host, target=sdk.target, cpu=CPU, variant=TARGETS[VERIFY_ARCH], arch=VERIFY_ARCH))
        cmd.append(f"-DCMAKE_TOOLCHAIN_FILE={tc}")
    if shutil.which("ninja"):
        cmd[5:5] = ["-G", "Ninja"]
    out = _run(cmd, sdk.env if qnx else dict(os.environ), log)
    db = build / "compile_commands.json"
    return (db if db.is_file() else None), out


def meson(root: Path, sdk, build: Path, extra: list[str], log: list, qnx: bool) -> tuple[Path | None, str]:
    if not shutil.which("meson"):
        log.append("meson not on PATH")
        return None, ""
    if not qnx:
        out = _run(["meson", "setup", str(build), str(root), *extra], dict(os.environ), log)
        db = build / "compile_commands.json"
        return (db if db.is_file() else None), out
    bindir = sdk.host / "usr/bin"
    cross = build.parent / "qnx-x86_64.cross"
    cross.write_text(
        "[binaries]\n"
        f"c = '{bindir / (TOOL + '-gcc')}'\ncpp = '{bindir / (TOOL + '-g++')}'\n"
        f"ar = '{bindir / (TOOL + '-ar')}'\nstrip = '{bindir / (TOOL + '-strip')}'\n"
        f"[host_machine]\nsystem = 'qnx'\ncpu_family = '{CPU}'\ncpu = '{CPU}'\nendian = 'little'\n"
        # as the qnx-ports meson cross files do: without libgcc_s, meson's link probes fail
        # (find_library('m') hits "hidden symbol __muldc3 ... referenced by DSO")
        "[built-in options]\nc_link_args = ['-lgcc_s']\ncpp_link_args = ['-lgcc_s']\n")
    out = _run(["meson", "setup", str(build), str(root), "--cross-file", str(cross), *extra], sdk.env, log)
    db = build / "compile_commands.json"
    return (db if db.is_file() else None), out


def per_file(root: Path) -> list[Unit]:
    srcs, hdr_dirs = [], {root}
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS and not d.startswith("."))
        d = Path(dirpath)
        for f in sorted(filenames):
            p = d / f
            if p.suffix in (".h", ".hpp", ".hh"):
                hdr_dirs.add(d)
                if d.name == "include" or d.parent.name == "include":
                    hdr_dirs.add(d.parent if d.parent.name == "include" else d)
            elif lang_of(p):
                srcs.append(p)
    inc = [f"-I{d}" for d in sorted(hdr_dirs)]
    return [Unit(source=p.resolve(), cwd=p.parent, lang=lang_of(p), flags=list(inc)) for p in srcs]


def linked_libraries(build: Path) -> set[str]:
    """Libraries the configured build links anywhere (-lX or libX.so/.a in build.ninja, CMake link.txt,
    and the LIBS / *_LDADD lines of generated Makefiles)."""
    out: set[str] = set()
    for f in [build / "build.ninja", *build.glob("**/link.txt")]:
        try:
            text = f.read_text(errors="replace")
        except OSError:
            continue
        out |= set(re.findall(r"(?:^|\s)-l([\w+.-]+)", text, re.M))
        out |= set(re.findall(r"\blib([\w+-]+)\.(?:so|a)\b", text))
    # autotools: what configure put in LIBS (AC_SEARCH_LIBS(socket, socket) -> LIBS = -lsocket)
    for f in build.glob("**/Makefile"):
        try:
            for m in re.finditer(r"^(?:LIBS|\w+_LDADD|\w+_LIBADD)\s*=(.*)$", f.read_text(errors="replace"), re.M):
                out |= set(re.findall(r"-l([\w+.-]+)", m.group(1)))
        except OSError:
            continue
    return out


def _norm(msg: str) -> str:
    return re.sub(r"\s+", " ", re.sub(r"/\S+", "", msg)).strip().lower()


def _configure_errors(name: str, out: str, build: Path, root: Path) -> list[dict]:
    return autotools_errors(out, root) if name == "autotools" else configure_errors(out, build, root)


def compile_units(root: Path, sdk, work: Path, configure_args: list[str], log: list) -> tuple:
    """Return (units, how, QNX-only configure errors, libraries the QNX build links, configure info).

    A configure error is QNX-only when the host configure of the same project does not report the
    same message (tio's `Lua could not be found!` fails on a host without Lua too, so it is not one).
    CMake, Meson and autotools stop at the first error, so later checks were never run: said in info."""
    info: dict = {"qnx_errors": [], "host_too": [], "note": ""}
    for db in (root / "compile_commands.json", root / "build" / "compile_commands.json"):
        if db.is_file():
            units = from_compile_db(db, root)
            if units:
                return units, f"the project's {db.relative_to(root)}", [], linked_libraries(db.parent), info
    auto = lambda r, k, b, e, lg, qnx: autotools(r, k, b, e, lg, qnx, _run)  # noqa: E731
    systems = [(name, fn) for name, fn, f in (("CMake", cmake, "CMakeLists.txt"), ("Meson", meson, "meson.build"),
                                              ("autotools", auto, "configure"))
               if (root / f).is_file()]
    for name, fn in systems:
        build = work / "build-qnx"
        db, out = fn(root, sdk, build, configure_args, log, qnx=True)
        if db and (units := from_compile_db(db, root)):
            # the host's own configure too, as a fallback baseline per unit (verify_compile.run_unit)
            hdb, _ = fn(root, sdk, work / "build-host", configure_args, log, qnx=False)
            info["host_units"] = {u.source: u for u in from_compile_db(hdb, root)} if hdb else {}
            return units, f"{name} configured for QNX 8.0 ({VERIFY_ARCH})", [], linked_libraries(build), info
        qerrs = _configure_errors(name, out, build, root)
        hbuild = work / "build-host"
        hdb, hout = fn(root, sdk, hbuild, configure_args, log, qnx=False)
        host_msgs = {_norm(e["message"]) for e in _configure_errors(name, hout, hbuild, root)}
        info["host_too"] = [e for e in qerrs if _norm(e["message"]) in host_msgs]
        info["qnx_errors"] = [e for e in qerrs if _norm(e["message"]) not in host_msgs]
        info["note"] = (f"the QNX {name} configure stopped at its first error; checks after it were never run")
        if hdb and (units := from_compile_db(hdb, root)):
            return units, f"{name} configured for the host (the QNX configure failed)", info["qnx_errors"], set(), info
        if info["host_too"]:
            info["note"] += "; the host configure failed too, so units are guessed per file"
        return (per_file(root), f"each file on its own ({name} configure failed for QNX and the host)",
                info["qnx_errors"], set(), info)
    return per_file(root), "each file on its own (no usable build system; include paths guessed)", [], set(), info
