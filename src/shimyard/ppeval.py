"""Evaluate C preprocessor conditions as the QNX 8.0 toolchain would see them.

A finding inside `#ifdef __linux__` is not a porting problem: QNX never
compiles that branch. A finding inside `#ifndef __QNX__` has already been
ported. To tell these apart the scanner needs the enclosing `#if` chain and a
way to evaluate it, which is why the C side uses tree-sitter rather than
line regexes.

Values are three-state: True, False, or None (depends on something we cannot
know, such as HAVE_FOO from a configure script).
"""
from __future__ import annotations

import re
from collections.abc import Iterator
from contextlib import contextmanager
from contextvars import ContextVar
from dataclasses import dataclass, field

from tree_sitter import Node

# Macros the QNX 8.0 qcc/q++ toolchain defines (or that QNX headers define).
QNX_TRUE = {
    "__QNX__": 800, "__QNXNTO__": 1, "__unix__": 1, "__unix": 1, "__ELF__": 1,
    "__GNUC__": 12, "__STDC__": 1, "_QNX_SOURCE": None,
    "_NTO_VERSION": 800,  # deprecated in 8.0 but still defined; "version number times 100"
}

# Platform macros that are never defined when targeting QNX.
OS_FALSE = {
    "__linux__", "__linux", "linux", "__gnu_linux__", "__GLIBC__", "__GNU_LIBRARY__",
    "__ANDROID__", "ANDROID", "__BIONIC__", "_WIN32", "_WIN64", "WIN32", "_WINDOWS",
    "__WIN32__", "__MINGW32__", "__MINGW64__", "__CYGWIN__", "__MSYS__", "_MSC_VER",
    "__APPLE__", "__MACH__", "__FreeBSD__", "__FreeBSD_kernel__", "__NetBSD__",
    "__OpenBSD__", "__DragonFly__", "__bsdi__", "BSD", "__sun", "__sun__", "sun",
    "__SVR4", "__svr4__", "_AIX", "__hpux", "__sgi", "__osf__", "__MVS__", "__PASE__",
    "__OS400__", "__HAIKU__", "__EMSCRIPTEN__", "__wasi__", "__Fuchsia__", "__GNU__",
    "__CYGWIN32__", "__VXWORKS__", "__vxworks", "__rtems__", "__ZEPHYR__", "__NuttX__",
    "__serenity__", "__managarm__", "__OHOS__", "__MUSL__", "__UCLIBC__", "__illumos__",
}
# Names of operating systems, for describing platform lists in messages.
OS_LABEL = {
    "__linux__": "Linux", "__linux": "Linux", "linux": "Linux", "__gnu_linux__": "Linux",
    "__GLIBC__": "glibc", "__ANDROID__": "Android", "_WIN32": "Windows", "_WIN64": "Windows",
    "WIN32": "Windows", "__MINGW32__": "MinGW", "__CYGWIN__": "Cygwin", "__APPLE__": "Apple",
    "__MACH__": "Mach", "__FreeBSD__": "FreeBSD", "__NetBSD__": "NetBSD",
    "__OpenBSD__": "OpenBSD", "__DragonFly__": "DragonFly", "BSD": "BSD", "__sun": "Solaris",
    "__sun__": "Solaris", "sun": "Solaris", "_AIX": "AIX", "__hpux": "HP-UX",
    "__MVS__": "z/OS", "__PASE__": "IBM i", "__HAIKU__": "Haiku",
    "__EMSCRIPTEN__": "Emscripten", "__GNU__": "Hurd", "__Fuchsia__": "Fuchsia",
    "__MSYS__": "MSYS", "_MSC_VER": "MSVC", "__wasi__": "WASI",
}
QNX_NAMES = {"__QNX__", "__QNXNTO__", "QNX", "__QNXTARGET__", "Q_OS_QNX", "OS_QNX",
             "__QNX_SOURCE", "_QNX_SOURCE"}
# QNX-specific macros that are false on QNX 8.0: io-pkt is discontinued (io-sock replaced it).
QNX8_FALSE = {"QNX_IOPKT", "__QNX_IOPKT__"}

# Framework spellings: Q_OS_LINUX, OS(LINUX), BOOST_OS_LINUX, PLATFORM_LINUX ...
_FW_OS = re.compile(r"(?:^|_)(?:OS|PLATFORM|TARGET_OS|SYSTEM)_?(LINUX|ANDROID|WIN(?:DOWS|32)?|"
                    r"MAC(?:OS)?|DARWIN|IOS|FREEBSD|NETBSD|OPENBSD|SOLARIS|AIX|HAIKU|QNX|"
                    r"UNIX|POSIX|BSD4?|CYGWIN|FUCHSIA|EMSCRIPTEN|WASI|HURD)$")
# configure-style probes for Linux-only headers (accept4, recvmmsg/sendmmsg and inotify_init1 are left
# out on purpose: QNX 8.0 has them, in libsocket and libfsnotify): HAVE_SYS_EPOLL_H, HAVE_LINUX_INPUT_H ...
_HAVE_LINUX = re.compile(r"^HAVE_(?:LINUX_\w+|SYS_(?:EPOLL|EVENTFD|TIMERFD|SIGNALFD|PRCTL|"
                         r"SYSINFO|SENDFILE|VFS|STATFS|AUXV|SYSMACROS)_H|EPOLL\w*|EVENTFD|"
                         r"TIMERFD\w*|SIGNALFD|PRCTL|SYSINFO|SCHED_SETAFFINITY|"
                         r"PTHREAD_SETAFFINITY_NP|MEMFD_CREATE|DUP3|SPLICE|"
                         r"SENDFILE|GETRANDOM|STATFS|MREMAP|ERROR_H|EXECINFO_H|BACKTRACE|"
                         r"BYTESWAP_H|SYS_SYSCALL_H|SYSCALL|GETAUXVAL|"
                         r"MALLINFO2|PROGRAM_INVOCATION_\w+|LIBPROCPS|LIBUDEV|LIBSYSTEMD|"
                         r"SYSTEMD|SO_PEERCRED|STRUCT_UCRED|AF_PACKET|"
                         r"AF_NETLINK|NETLINK)$")
# Feature tests: HAVE_EPOLL, USE_INOTIFY, NGX_HAVE_EPOLL, EV_USE_EPOLL, CONFIG_FOO, FOO_SUPPORT ...
# Version and variant macros that only other systems define (_AIX71, __FreeBSD_version, TARGET_OS_IPHONE).
_OS_VERSION_FALSE = re.compile(r"^(_AIX\d+|__FreeBSD_version|__NetBSD_Version__|__OpenBSD_version|"
                               r"__DragonFly_version|__MAC_OS_X_VERSION_\w+|__IPHONE_OS_VERSION_\w+|"
                               r"__ANDROID_API__|TARGET_OS_\w+|__GLIBC_MINOR__|__sun_\w+)$")
FEATURE_RE = re.compile(r"(?:^|_)(?:HAVE|USE|ENABLE|WITH|HAS)_|^(?:CONFIG|FEATURE|SUPPORT)_|_(?:SUPPORT|ENABLED)$")
# Macros whose truth is unknown but which are never about the target OS.
NEUTRAL = re.compile(r"^(?:__cplusplus|NDEBUG|DEBUG|_DEBUG|__STDC_VERSION__|__has_\w+)$")


def fw_os_value(name: str) -> bool | None:
    m = _FW_OS.search(name.upper())
    if not m:
        return None
    os_ = m.group(1)
    if os_ in ("QNX", "UNIX", "POSIX"):
        return True
    return False


@dataclass
class Config:
    """Macros a real QNX build defines, from `qcc -dM -E` (verify, --qnx-macros), -D flags and a
    generated config header. complete: the set is everything the translation unit defined (verify),
    so a macro not in it is undefined; otherwise only `undefined` names (config.h's
    `/* #undef HAVE_X */`) are known to be false. Names the project #defines itself (include guards,
    local fallbacks) are not trusted to the end-of-file state and keep the heuristics."""
    defined: dict = field(default_factory=dict)
    undefined: set = field(default_factory=set)
    complete: bool = False
    project_defines: set = field(default_factory=set)


# The configuration the evaluator reads while one file is analysed. A ContextVar, set only inside
# `using_config`, so the value is scoped to that block, restored afterwards (also on an exception),
# and private to each thread or asyncio task: two scans in one process cannot see each other's.
_CFG: ContextVar[Config | None] = ContextVar("shimyard_ppeval_config", default=None)


@contextmanager
def using_config(cfg: Config | None) -> Iterator[None]:
    """Evaluate `#if` conditions with this build configuration inside the block."""
    token = _CFG.set(cfg)
    try:
        yield
    finally:
        _CFG.reset(token)


def _configured(name: str) -> bool | None:
    c = _CFG.get()
    if c is None or name in c.project_defines or name.startswith("__has_"):
        return None
    if name in c.defined:
        return True
    if name in c.undefined or c.complete:
        return False
    return None


def macro_truth(name: str) -> bool | None:
    """Is `defined(name)` true on QNX? None when unknown."""
    if name in QNX_TRUE or name in QNX_NAMES:
        return True
    if name in OS_FALSE or name in QNX8_FALSE or _OS_VERSION_FALSE.match(name):
        return False
    v = _configured(name)
    if v is not None:
        return v
    if _HAVE_LINUX.match(name):
        return False
    return fw_os_value(name)


def macro_value(name: str) -> int | None:
    c = _CFG.get()
    if c is not None and name in c.defined and name not in c.project_defines:
        return _num(str(c.defined[name]).strip("() ")) if c.defined[name] != "" else None
    if name in QNX_TRUE:
        v = QNX_TRUE[name]
        return 1 if v is None else v
    if name in QNX_NAMES:
        return 1
    t = macro_truth(name)
    if t is False:
        return 0
    if t is True:
        return 1
    return None


# C library macros: false on QNX, but they name a libc, not an operating system. `#if __GLIBC__ >= 2`
# is a libc check where QNX correctly takes the other branch, so they are not "OS lists".
LIBC_MACROS = {"__GLIBC__", "__GNU_LIBRARY__", "__BIONIC__", "__MUSL__", "__UCLIBC__"}
# Systems close enough to QNX (POSIX, Unix-like) that a branch for them is often meant for QNX too.
# A branch only for Windows, MSVC, MinGW, z/OS, Emscripten ... is almost always right to skip on QNX.
_UNIX_STRICT = {"__linux__", "__linux", "linux", "__gnu_linux__"}
_BSD = {"__FreeBSD__", "__FreeBSD_kernel__", "__NetBSD__", "__OpenBSD__", "__DragonFly__", "__bsdi__", "BSD"}
_UNIX_LOOSE = _UNIX_STRICT | _BSD | {"__ANDROID__", "ANDROID", "__APPLE__", "__MACH__", "__sun", "__sun__", "sun",
                              "__SVR4", "__svr4__", "_AIX", "__hpux", "__sgi", "__osf__", "__HAIKU__", "__GNU__",
                              "__illumos__"}


def is_os_macro(name: str) -> bool:
    if name in LIBC_MACROS:
        return False
    return name in OS_FALSE or name in QNX_NAMES or fw_os_value(name) is not None


def unix_like_os(name: str, strict: bool = False) -> bool:
    """Is this OS macro a Unix-like system QNX often behaves like? strict: Linux only (a branch for a single
    BSD is usually BSD-specific code; a single `#ifdef __linux__ ... #else` is the case worth a look)."""
    if name in (_UNIX_STRICT if strict else _UNIX_LOOSE):
        return True
    m = _FW_OS.search(name.upper())
    if not m:
        return False
    os_ = m.group(1)
    return os_ == "LINUX" or (not strict and os_ in {"FREEBSD", "NETBSD", "OPENBSD", "BSD", "BSD4", "ANDROID", "MAC",
                                                     "MACOS", "DARWIN", "IOS", "SOLARIS", "AIX", "HAIKU", "HURD"})


def is_qnx_macro(name: str) -> bool:
    return name in QNX_NAMES or (fw_os_value(name) is True and "QNX" in name.upper())


def _num(text: str) -> int | None:
    t = text.rstrip("uUlL")
    try:
        return int(t, 0)
    except ValueError:
        try:
            return int(t, 8) if t.startswith("0") else None
        except ValueError:
            return None


@dataclass
class CondInfo:
    """What a condition says about platforms, for reporting."""
    os_macros: set[str] = field(default_factory=set)
    feature_macros: set[str] = field(default_factory=set)
    mentions_gnu_source: bool = False


def scan_macros(node: Node, info: CondInfo) -> CondInfo:
    stack = [node]
    while stack:
        n = stack.pop()
        if n.type == "identifier":
            name = n.text.decode(errors="replace")
            if is_os_macro(name):
                info.os_macros.add(name)
            elif FEATURE_RE.search(name):
                info.feature_macros.add(name)
            if name == "_GNU_SOURCE":
                info.mentions_gnu_source = True
        elif n.type == "call_expression":
            fn = n.child_by_field_name("function")
            args = n.child_by_field_name("arguments")
            if fn is not None and fn.text in (b"OS", b"PLATFORM") and args is not None:
                for a in args.named_children:
                    nm = f"OS_{a.text.decode(errors='replace')}"
                    if fw_os_value(nm) is not None:
                        info.os_macros.add(nm)
                continue
        stack.extend(n.children)
    return info


def evaluate(node: Node | None) -> int | None:
    """Evaluate a preprocessor expression node. Returns int or None (unknown)."""
    if node is None:
        return None
    t = node.type
    if t == "preproc_defined":
        ids = [c for c in node.named_children if c.type == "identifier"]
        if not ids:
            return None
        v = macro_truth(ids[0].text.decode(errors="replace"))
        return None if v is None else int(v)
    if t == "identifier":
        return macro_value(node.text.decode(errors="replace"))
    if t == "number_literal":
        return _num(node.text.decode(errors="replace"))
    if t == "char_literal":
        return None
    if t == "parenthesized_expression":
        inner = node.named_children
        return evaluate(inner[0]) if inner else None
    if t == "unary_expression":
        op = node.child_by_field_name("operator")
        arg = node.child_by_field_name("argument")
        v = evaluate(arg)
        if v is None:
            return None
        o = op.text.decode() if op is not None else ""
        if o == "!":
            return int(not v)
        if o == "-":
            return -v
        if o == "~":
            return ~v
        return v
    if t == "binary_expression":
        op = node.child_by_field_name("operator")
        o = op.text.decode() if op is not None else ""
        a = evaluate(node.child_by_field_name("left"))
        if o == "&&":
            if a == 0:
                return 0
            b = evaluate(node.child_by_field_name("right"))
            if b == 0:
                return 0
            if a is None or b is None:
                return None
            return 1
        if o == "||":
            if a not in (None, 0):
                return 1
            b = evaluate(node.child_by_field_name("right"))
            if b not in (None, 0):
                return 1
            if a is None or b is None:
                return None
            return 0
        b = evaluate(node.child_by_field_name("right"))
        if a is None or b is None:
            return None
        try:
            return {
                "==": lambda: int(a == b), "!=": lambda: int(a != b),
                "<": lambda: int(a < b), "<=": lambda: int(a <= b),
                ">": lambda: int(a > b), ">=": lambda: int(a >= b),
                "+": lambda: a + b, "-": lambda: a - b, "*": lambda: a * b,
                "/": lambda: a // b if b else None, "%": lambda: a % b if b else None,
                "&": lambda: a & b, "|": lambda: a | b, "^": lambda: a ^ b,
                "<<": lambda: a << b, ">>": lambda: a >> b,
            }[o]()
        except (KeyError, ValueError, OverflowError):
            return None
    if t == "conditional_expression":
        c = evaluate(node.child_by_field_name("condition"))
        if c is None:
            return None
        return evaluate(node.child_by_field_name("consequence" if c else "alternative"))
    if t == "call_expression":
        fn = node.child_by_field_name("function")
        args = node.child_by_field_name("arguments")
        name = fn.text.decode(errors="replace") if fn is not None else ""
        if name in ("OS", "PLATFORM") and args is not None and args.named_children:
            v = fw_os_value("OS_" + args.named_children[0].text.decode(errors="replace"))
            return None if v is None else int(v)
        if name == "__has_include" and args is not None:
            from .headers import header_missing_on_qnx  # local import avoids a cycle
            inner = args.text.decode(errors="replace").strip("()<>\" ")
            return 0 if header_missing_on_qnx(inner) else None
        return None
    return None


def directive_condition(node: Node) -> tuple[int | None, Node | None, str]:
    """For #if/#elif/#ifdef/#ifndef nodes: (value, condition node, source text)."""
    t = node.type
    if t in ("preproc_if", "preproc_elif"):
        c = node.child_by_field_name("condition")
        return evaluate(c), c, c.text.decode(errors="replace") if c is not None else ""
    if t in ("preproc_ifdef", "preproc_elifdef"):
        name = node.child_by_field_name("name")
        neg = node.children and node.children[0].type in ("#ifndef", "#elifndef")
        nm = name.text.decode(errors="replace") if name is not None else ""
        v = macro_truth(nm)
        if v is None:
            val = None
        else:
            val = int(not v) if neg else int(v)
        return val, name, ("!" if neg else "") + f"defined({nm})"
    return None, None, ""


COND_TYPES = ("preproc_if", "preproc_elif", "preproc_ifdef", "preproc_elifdef")


@dataclass
class Guard:
    live: int | None              # 1 compiled on QNX, 0 never compiled, None unknown
    conditions: list[str]          # outermost first, e.g. ["defined(__linux__)", "!HAVE_X"]
    feature_guarded: bool          # inside a positive HAVE_*/USE_* style test
    qnx_specific: bool             # inside a branch that only QNX takes


def guard_of(node: Node) -> Guard:
    live: int | None = 1
    conds: list[str] = []
    feature = False
    qnx_only = False
    child = node
    parent = node.parent
    while parent is not None:
        if parent.type in COND_TYPES:
            alt = parent.child_by_field_name("alternative")
            in_alt = alt is not None and alt.start_byte <= child.start_byte and child.end_byte <= alt.end_byte
            cond_node_field = parent.child_by_field_name("condition") or parent.child_by_field_name("name")
            in_cond = (cond_node_field is not None and cond_node_field.start_byte <= child.start_byte
                       and child.end_byte <= cond_node_field.end_byte)
            if not in_cond:
                val, cnode, text = directive_condition(parent)
                if in_alt:
                    val = None if val is None else int(not val)
                    text = f"!({text})"
                else:
                    info = scan_macros(cnode, CondInfo()) if cnode is not None else CondInfo()
                    neg = parent.type == "preproc_ifdef" and parent.children[0].type == "#ifndef"
                    if info.feature_macros and not neg and val is None:
                        feature = True
                    if any(is_qnx_macro(m) for m in info.os_macros) and val == 1 and not neg:
                        qnx_only = True
                conds.append(text)
                if val == 0:
                    live = 0
                elif val is None and live == 1:
                    live = None
        child = parent
        parent = parent.parent
    conds.reverse()
    return Guard(live, conds, feature, qnx_only)
