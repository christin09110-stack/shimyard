"""Read the top-level variables of an APKBUILD without executing it.

APKBUILDs are shell scripts. Sourcing them would run whatever they contain,
so this module only understands plain assignments and the parameter
expansions that aports actually uses for `source=` and `builddir=`
($v, ${v}, ${v%pat}, ${v%%pat}, ${v#pat}, ${v##pat}, ${v//a/b}, ${v/a/b},
${v:off:len}). Anything else (command substitution, functions) is left
unexpanded and the caller treats the package as unresolvable.
"""
from __future__ import annotations

import fnmatch
import re

ASSIGN_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)=(.*)$")


def _read_value(lines: list[str], i: int, rest: str) -> tuple[str, int]:
    """Return (raw value, next line index). Handles quoted multi-line values."""
    rest = rest.rstrip("\n")
    if rest[:1] in ('"', "'"):
        q = rest[0]
        buf = rest[1:]
        while True:
            # closing quote not preceded by backslash
            idx = _find_close(buf, q)
            if idx >= 0:
                return buf[:idx], i + 1
            i += 1
            if i >= len(lines):
                return buf, i
            buf += "\n" + lines[i].rstrip("\n")
    # unquoted: up to first whitespace / comment
    val = re.split(r"\s+#|\s", rest, maxsplit=1)[0]
    return val, i + 1


def _find_close(buf: str, q: str) -> int:
    j = 0
    while j < len(buf):
        c = buf[j]
        if c == "\\" and q == '"':
            j += 2
            continue
        if c == q:
            return j
        j += 1
    return -1


def _shell_glob_to_re(pat: str) -> str:
    return fnmatch.translate(pat)[4:-3] if pat else ""


def _trim(val: str, op: str, pat: str) -> str:
    if op in ("%", "%%"):
        cands = range(len(val), -1, -1) if op == "%" else range(0, len(val) + 1)
        for k in cands:
            if fnmatch.fnmatchcase(val[k:], pat):
                return val[:k]
        return val
    cands = range(0, len(val) + 1) if op == "#" else range(len(val), -1, -1)
    for k in cands:
        if fnmatch.fnmatchcase(val[:k], pat):
            return val[k:]
    return val


EXPAND_RE = re.compile(r"\$\{([^{}]+)\}|\$([A-Za-z_][A-Za-z0-9_]*)")


class Unresolvable(Exception):
    pass


def expand(s: str, env: dict[str, str], depth: int = 0) -> str:
    if depth > 8:
        raise Unresolvable(s)
    if "$(" in s or "`" in s:
        raise Unresolvable(s)

    def rep(m: re.Match) -> str:
        if m.group(2):
            name = m.group(2)
            if name not in env:
                raise Unresolvable(name)
            return env[name]
        body = m.group(1)
        mm = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)(.*)$", body)
        if not mm:
            raise Unresolvable(body)
        name, op = mm.group(1), mm.group(2)
        if name not in env:
            raise Unresolvable(name)
        val = env[name]
        if not op:
            return val
        if op.startswith("//") or op.startswith("/"):
            glob = op.startswith("//")
            spec = op[2:] if glob else op[1:]
            a, _, b = spec.partition("/")
            a = expand(a, env, depth + 1)
            b = expand(b, env, depth + 1)
            return val.replace(a, b) if glob else val.replace(a, b, 1)
        for o in ("%%", "%", "##", "#"):
            if op.startswith(o):
                return _trim(val, o, expand(op[len(o):], env, depth + 1))
        mo = re.match(r"^:(\d+)(?::(\d+))?$", op)
        if mo:
            off = int(mo.group(1))
            return val[off: off + int(mo.group(2))] if mo.group(2) else val[off:]
        mo = re.match(r"^:-(.*)$", op)
        if mo:
            return val or expand(mo.group(1), env, depth + 1)
        raise Unresolvable(body)

    return EXPAND_RE.sub(rep, s)


def read_apkbuild(text: str) -> dict[str, str]:
    """Return expanded top-level variables. Variables that cannot be
    expanded keep their raw text under the key '<name>__raw'."""
    lines = text.splitlines()
    env: dict[str, str] = {"srcdir": "$srcdir", "CARCH": "x86_64", "CTARGET_ARCH": "x86_64"}
    i = 0
    depth = 0
    while i < len(lines):
        line = lines[i]
        stripped = line.strip()
        # skip function bodies
        if re.match(r"^[A-Za-z_][A-Za-z0-9_]*\(\)\s*\{", stripped):
            depth += 1
            i += 1
            while i < len(lines) and depth > 0:
                if lines[i].startswith("}"):
                    depth = 0
                i += 1
            continue
        m = ASSIGN_RE.match(line)
        if m and not line.startswith(" ") and not line.startswith("\t"):
            name = m.group(1)
            raw, i = _read_value(lines, i, m.group(2))
            try:
                env[name] = expand(raw, env)
            except Unresolvable:
                env[name + "__raw"] = raw
            continue
        i += 1
    return env


def source_urls(env: dict[str, str]) -> list[str]:
    src = env.get("source", "")
    out = []
    for tok in src.split():
        url = tok.split("::", 1)[1] if "::" in tok else tok
        if "://" in url:
            out.append(url)
    return out
