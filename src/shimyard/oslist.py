"""Platform-list checks (PS301-PS303): `#if` chains that name other systems but leave QNX out.

A branch for a list of Unix-like systems is often meant for QNX too; a single
`#ifdef __linux__ ... #else` is worth a look; a branch for Windows or z/OS is not.
Chains that already have a QNX branch further down are skipped.
"""
from __future__ import annotations

from tree_sitter import Node

from .facts import _IDENT, _txt
from .ppeval import evaluate, guard_of, is_os_macro, is_qnx_macro, macro_truth, unix_like_os


def _oslist(cond: Node) -> tuple[list[str], list[str], bool]:
    """OS macros tested positively / negatively in a condition, and whether QNX is named."""
    pos, neg = [], []
    names_qnx = False

    def walk(n: Node, negated: bool):
        nonlocal names_qnx
        if n.type == "unary_expression" and _txt(n.child_by_field_name("operator")) == "!":
            walk(n.child_by_field_name("argument"), not negated)
            return
        if n.type in ("preproc_defined", "identifier"):
            nm = _txt(n).replace("defined", "").strip("() ")
            if is_qnx_macro(nm):
                names_qnx = True
            elif is_os_macro(nm):
                (neg if negated else pos).append(nm)
            return
        for c in n.named_children:
            walk(c, negated)

    walk(cond, False)
    return pos, neg, names_qnx


def _chain_after(cn: Node) -> tuple[bool, bool]:
    """(has an #else/#elif, a later #elif names QNX) for a conditional directive."""
    alt = cn.child_by_field_name("alternative")
    has_else = alt is not None
    while alt is not None:
        c = alt.child_by_field_name("condition") or alt.child_by_field_name("name")
        if c is not None and any(is_qnx_macro(x) for x in _IDENT.findall(_txt(c))):
            return has_else, True
        alt = alt.child_by_field_name("alternative")
    return has_else, False


def platform_list_findings(r, mode: str, facts, emit) -> None:
    for cn in facts.conds:
        cond = cn.child_by_field_name("condition")
        has_else, later_qnx = _chain_after(cn)
        if later_qnx:
            continue  # a later #elif already gives QNX its own branch
        if cond is None:  # #ifdef X / #ifndef X
            nm = cn.child_by_field_name("name")
            if mode != "positive" or nm is None or cn.children[0].type not in ("#ifdef", "#elifdef"):
                continue
            name = _txt(nm)
            if has_else and is_os_macro(name) and not is_qnx_macro(name) \
                    and unix_like_os(name, strict=True) and macro_truth(name) is False:
                emit(r, cn, name)
            continue
        pos, neg, qnx = _oslist(cond)
        if qnx:
            continue
        upos = sorted({x for x in pos if unix_like_os(x)})
        only_os = all(is_os_macro(x) or x == "defined" for x in _IDENT.findall(_txt(cond)))
        if mode == "positive" and upos and evaluate(cond) == 0 and (
                len(set(pos)) >= 2 or (only_os and has_else and any(unix_like_os(x, strict=True) for x in upos))):
            emit(r, cn, " || ".join(sorted(set(pos))))
        elif mode == "negative" and len(set(neg)) >= 2 and not pos and evaluate(cond) in (1, None) \
                and any(unix_like_os(x) for x in neg):
            emit(r, cn, " && ".join("!" + x for x in sorted(set(neg))))
    if mode == "error":
        for en in facts.errors:
            g = guard_of(en)
            if g.live in (1, None) and g.conditions and any(
                    is_os_macro(x) for c in g.conditions for x in _IDENT.findall(c)):
                emit(r, en, "#error")
