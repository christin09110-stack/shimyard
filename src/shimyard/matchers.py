"""Matchers added from verify misses on tio and nng, kept out of scanner.py.

  declares_functions  {names: [delay], unless: regex}
      the file declares or defines a function with a name QNX's own headers already declare
      with another type (QNX <unistd.h>: `unsigned delay(unsigned)`); `unless` is a regex for
      a declaration that matches QNX's signature and so does not clash
  uses_without        {symbols: [...], calls: [...], headers: [...], unless_headers: [...]}
      a name used in a file that includes none of `headers` (where QNX declares it), when the
      project does not #define the name anywhere itself; `unless_headers` are other headers
      known to supply it (glib.h defines MAX/MIN)
  positional_init     {types: [itimerspec]}
      a brace initializer of a struct whose member order differs between Linux and QNX, written
      without designators: QNX's struct itimerspec is {it_value, it_interval}, Linux's is
      {it_interval, it_value}. Two different members, or one non-zero member, give a timer that
      compiles on QNX and behaves differently (a one-shot that never fires). {0} and {x, x} are fine.
  mask_combo          {all: [EPOLLET, EPOLLOUT], none: [EPOLLONESHOT], message: "..."}
      one OR-ed flag mask (an expression of |, parentheses and casts, or a macro body line) that
      names every flag in `all` and none in `none`; reported once per mask with its own message
"""
from __future__ import annotations

import fnmatch
import re

from .facts import FileFacts, _txt


def apply_extra(r, m: dict, facts: FileFacts, emit, call_sites, ident_sites, project_defines) -> None:
    df = m.get("declares_functions")
    if df:
        unless = re.compile(df["unless"]) if df.get("unless") else None
        seen = set()
        for name, node in facts.func_decls:
            if name not in df["names"] or name in seen:
                continue
            decl = node.parent
            while decl is not None and decl.type not in ("declaration", "function_definition"):
                decl = decl.parent
            head = _txt(decl).split("{")[0] if decl is not None else _txt(node)
            if unless and unless.search(" ".join(head.split())):
                continue
            seen.add(name)
            emit(r, node, name)
    pi = m.get("positional_init")
    if pi:
        for ty, node in facts.inits:
            name = next((t for t in pi["types"] if re.search(rf"\b{t}\b", ty)), None)
            if name and _order_matters(node):
                emit(r, node, name)
    mc = m.get("mask_combo")
    if mc:
        first, seen = mc["all"][0], set()
        for node, line in ident_sites(first):
            mask = _mask_text(node, line)
            key = (line or node.start_point[0] + 1, mask)
            if key in seen or not all(re.search(rf"\b{f}\b", mask) for f in mc["all"]):
                continue
            if any(re.search(rf"\b{f}\b", mask) for f in mc.get("none", [])):
                continue
            seen.add(key)
            emit(r, node, "|".join(mc["all"]), line=line, message=mc.get("message"))
    uw = m.get("uses_without")
    if uw:
        heads = set(uw.get("headers", [])) | set(uw.get("unless_headers", []))
        if any(fnmatch.fnmatchcase(h, pat) for h in facts.included for pat in heads):
            return
        for s in uw.get("symbols", []):
            if s in project_defines:
                continue
            sites = ident_sites(s)
            if sites:
                node, line = sites[0]
                more = f" (and {len(sites) - 1} more uses in this file)" if len(sites) > 1 else ""
                emit(r, node, s, more, line=line)
        for c in uw.get("calls", []):
            if c in project_defines:
                continue
            sites = call_sites(c)
            if sites:
                node, _, line = sites[0]
                more = f" (and {len(sites) - 1} more uses in this file)" if len(sites) > 1 else ""
                emit(r, node, c, more, line=line)


_MASK_NODES = {"binary_expression", "parenthesized_expression", "cast_expression"}


def _mask_text(node, line) -> str:
    """The whole flag mask a name sits in: climb |-expressions, parentheses and casts. A name in a
    macro body has no expression node, so its source line stands for the mask."""
    if line is not None:              # node is the #define body; take the line the name is on
        body = _txt(node).splitlines()
        k = line - (node.start_point[0] + 1)
        return body[k] if 0 <= k < len(body) else _txt(node)
    while node.parent is not None and node.parent.type in _MASK_NODES:
        node = node.parent
    return _txt(node)


def _order_matters(init) -> bool:
    items = [c for c in init.named_children if c.type != "comment"]
    if any(c.type in ("initializer_pair", "field_designator") for c in items):
        return False                       # designated: .it_value = ...
    texts = [re.sub(r"\s+", "", _txt(c)) for c in items]
    if len(texts) == 2:
        return texts[0] != texts[1]
    return len(texts) == 1 and bool(re.sub(r"[{}0Ll,]", "", texts[0]))


_DEFINE = re.compile(rb"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)", re.M)


def defined_in(src: bytes) -> set[str]:
    """Every name a file #defines (for the project-wide set)."""
    return {m.group(1).decode() for m in _DEFINE.finditer(src)}


def links_library(text: str, lib: str) -> bool:
    """The build links `lib` (or searches for it): -lsocket, target_link_libraries(... socket),
    find_library/dependency('socket'), AC_SEARCH_LIBS(f, [socket]), AC_CHECK_LIB(socket, f).
    A bare word is not enough: AC_CHECK_FUNCS([socket]) and <sys/socket.h> checks link nothing."""
    w = rf"\b{re.escape(lib)}\b"
    pats = [rf"-l{re.escape(lib)}\b", rf"(?:target_)?link_libraries\([^)]*{w}", rf"find_library\([^)]*{w}",
            rf"dependency\(\s*['\"]{re.escape(lib)}['\"]", rf"AC_SEARCH_LIBS\(\s*\[?\w+\]?\s*,\s*\[[^\]]*{w}",
            rf"AC_SEARCH_LIBS\(\s*\w+\s*,\s*[^,)]*{w}", rf"AC_CHECK_LIB\(\s*\[?{re.escape(lib)}\b"]
    return any(re.search(p, text) for p in pats)
