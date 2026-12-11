"""Facts tree-sitter gives us about one C/C++ file: includes, calls, names, #if directives.

`collect` walks the syntax tree once. Names used inside a preprocessor condition
(`#ifdef X`, `defined(X)`) and the name being `#define`d are not counted as uses,
and `#define` bodies (which tree-sitter leaves unparsed) are tokenized for calls
and names, so `#define WAIT(fd) epoll_wait(...)` is still seen.
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field
from pathlib import Path

from tree_sitter import Node
from .ppeval import guard_of

C_EXT = {".c", ".h"}
CXX_EXT = {".cc", ".cpp", ".cxx", ".c++", ".hh", ".hpp", ".hxx", ".h++", ".ipp", ".tcc"}
ELEM_BYTES = {"char": 1, "signed char": 1, "unsigned char": 1, "int8_t": 1, "uint8_t": 1, "short": 2,
              "int16_t": 2, "uint16_t": 2, "int": 4, "unsigned": 4, "float": 4, "int32_t": 4, "uint32_t": 4,
              "long": 8, "double": 8, "int64_t": 8, "uint64_t": 8, "size_t": 8, "void *": 8}
_CALL_IN_MACRO = re.compile(r"\b([A-Za-z_]\w*)\s*\(")
_IDENT = re.compile(r"\b[A-Za-z_]\w*\b")
_STRING = re.compile(r'"(?:\\.|[^"\\\n])*"')


@dataclass
class FileFacts:
    path: str
    lang: str
    includes: list = field(default_factory=list)      # (header, node, is_system)
    included: set = field(default_factory=set)        # every header name, either spelling
    calls: list = field(default_factory=list)         # (name, node, argc, line or None)
    idents: list = field(default_factory=list)        # (name, node, line or None)
    types: list = field(default_factory=list)         # (name, node)
    strings: list = field(default_factory=list)       # (text, node)
    conds: list = field(default_factory=list)         # conditional directive nodes
    defines: list = field(default_factory=list)       # (name, value, node)
    defined_names: set = field(default_factory=set)   # every #define'd name in the file
    func_defs: set = field(default_factory=set)       # functions defined in the file
    func_decls: list = field(default_factory=list)    # (name, declarator node) prototypes and definitions
    structs: list = field(default_factory=list)       # (name, node) definitions with a body
    arrays: list = field(default_factory=list)        # (bytes, node) local arrays
    vlas: list = field(default_factory=list)          # local arrays sized at run time
    errors: list = field(default_factory=list)        # #error nodes
    fields: list = field(default_factory=list)        # (text of a->b / a.b expression, node)
    int_inits: list = field(default_factory=list)     # (called function, node) for `int x = f(...)`
    loop_calls: set = field(default_factory=set)      # ids of call nodes inside a loop body
    inits: list = field(default_factory=list)         # (declared/literal type text, initializer_list node)


def _lang_of(p: Path) -> str | None:
    ext = p.suffix.lower()
    if ext in C_EXT:
        return "c"
    if ext in CXX_EXT:
        return "cpp"
    return None


def _txt(n: Node | None) -> str:
    return n.text.decode(errors="replace") if n is not None and n.text is not None else ""


def _span_ids(*nodes) -> set:
    return {(n.start_byte, n.end_byte) for n in nodes if n is not None}


def _macro_body(f: FileFacts, arg: Node) -> None:
    """Tokenize a #define body (tree-sitter leaves it unparsed) for calls and names."""
    text = _STRING.sub('""', _txt(arg))
    base = arg.start_point[0] + 1
    seen_call = set()
    for m in _CALL_IN_MACRO.finditer(text):
        line = base + text.count("\n", 0, m.start())
        f.calls.append((m.group(1), arg, -1, line))
        seen_call.add(m.start(1))
    for m in _IDENT.finditer(text):
        if m.start() not in seen_call:
            f.idents.append((m.group(0), arg, base + text.count("\n", 0, m.start())))


def collect(tree, lang: str, path: str) -> FileFacts:
    f = FileFacts(path=path, lang=lang)
    stack = [(tree.root_node, False, False)]
    while stack:
        n, in_loop, in_cond = stack.pop()
        t = n.type
        skip_kids: set = set()
        cond_kids: set = set()
        if t == "preproc_include":
            p = n.child_by_field_name("path")
            raw = _txt(p)
            h = raw.strip('<>"')
            f.includes.append((h, n, raw.startswith("<")))
            f.included.add(h)
        elif t == "call_expression" and not in_cond:
            fn = n.child_by_field_name("function")
            name = _txt(fn) if fn is not None and fn.type in ("identifier", "qualified_identifier") else ""
            # std::bind / std::remove are C++ library calls, not the libc functions of that name
            name = "" if name.startswith(("std::", "::std::")) else name.split("::")[-1]
            args = n.child_by_field_name("arguments")
            argc = sum(1 for c in args.named_children if c.type != "comment") if args is not None else 0
            if name:
                f.calls.append((name, n, argc, None))
                if in_loop:
                    f.loop_calls.add(id(n))
        elif t == "identifier" and not in_cond and n.parent is not None and n.parent.type != "call_expression":
            f.idents.append((_txt(n), n, None))
        elif t == "type_identifier":
            f.types.append((_txt(n), n))
        elif t == "struct_specifier":
            nm = n.child_by_field_name("name")
            if nm is not None:
                f.types.append((_txt(nm), nm))
                if n.child_by_field_name("body") is not None:
                    f.structs.append((_txt(nm), n))
        elif t == "string_literal":
            f.strings.append((_txt(n).strip('"'), n))
        elif t in ("preproc_if", "preproc_elif", "preproc_ifdef", "preproc_elifdef"):
            f.conds.append(n)
            cond_kids = _span_ids(n.child_by_field_name("condition"), n.child_by_field_name("name"))
        elif t in ("preproc_def", "preproc_function_def"):
            nm = n.child_by_field_name("name")
            val = n.child_by_field_name("value")
            f.defines.append((_txt(nm), _txt(val).strip(), n))
            f.defined_names.add(_txt(nm))
            skip_kids = _span_ids(nm, val, n.child_by_field_name("parameters"))
            if val is not None:
                _macro_body(f, val)
        elif t == "preproc_call" and _txt(n.child_by_field_name("directive")) == "#error":
            f.errors.append(n)
        elif t == "function_definition":
            d = n.child_by_field_name("declarator")
            while d is not None and d.type in ("pointer_declarator", "function_declarator",
                                               "parenthesized_declarator", "reference_declarator"):
                inner = d.child_by_field_name("declarator")
                if d.type == "function_declarator" and inner is not None and inner.type == "identifier":
                    # a fallback QNX never compiles (`#ifndef HAVE_FORKPTY` when QNX has forkpty)
                    # does not provide the name there
                    if guard_of(n).live != 0:
                        f.func_defs.add(_txt(inner))
                    break
                d = inner
        elif t == "function_declarator":
            inner = n.child_by_field_name("declarator")
            if inner is not None and inner.type == "identifier":
                f.func_decls.append((_txt(inner), n))
        elif t == "initializer_list":
            ty = _init_type(n)
            if ty:
                f.inits.append((ty, n))
        elif t == "field_expression" and not in_cond:
            f.fields.append((_txt(n), n))
        elif t == "declaration" and n.parent is not None and n.parent.type == "compound_statement":
            ty = _txt(n.child_by_field_name("type"))
            for d in n.children_by_field_name("declarator"):
                d2 = d.child_by_field_name("declarator") if d.type == "init_declarator" else d
                if d.type == "init_declarator" and ty == "int":
                    v = d.child_by_field_name("value")
                    fn = v.child_by_field_name("function") if v is not None and v.type == "call_expression" else None
                    if fn is not None and fn.type == "identifier":
                        f.int_inits.append((_txt(fn), d))
                if d2 is not None and d2.type == "array_declarator":
                    size = d2.child_by_field_name("size")
                    st = _txt(size)
                    if st.isdigit():
                        f.arrays.append((int(st) * ELEM_BYTES.get(ty, 4), d2))
                    elif size is not None and lang == "c" and not n.has_error and _is_runtime_size(size):
                        f.vlas.append(d2)
        loop = in_loop or t in ("for_statement", "while_statement", "do_statement")
        for c in n.children:
            k = (c.start_byte, c.end_byte)
            if k in skip_kids:
                continue
            stack.append((c, loop, in_cond or k in cond_kids or t == "preproc_defined"))
    return f


def _init_type(n: Node) -> str:
    """The type a brace initializer initializes: `T x = {...}`, `T x{...}` (C++), `(T){...}`."""
    p = n.parent
    if p is not None and p.type == "init_declarator":
        decl = p.parent
        return _txt(decl.child_by_field_name("type")) if decl is not None else ""
    if p is not None and p.type == "compound_literal_expression":
        return _txt(p.child_by_field_name("type"))
    return ""


def _is_runtime_size(size: Node) -> bool:
    """A local array whose size is a variable or expression of variables (a VLA in C).

    Upper-case names are taken to be macros/enum constants (compile-time sizes)."""
    nodes = list(_walk(size))
    if any(n.type in ("sizeof_expression", "call_expression", "ERROR") for n in nodes):
        return False
    names = [_txt(n) for n in nodes if n.type == "identifier"]
    # constants are UPPER_CASE (BUFSZ) or CamelCase (MaxTextExtent, R_AARCH64_end); runtime sizes are snake_case
    return bool(names) and all(re.fullmatch(r"[a-z][a-z0-9_]*", nm) for nm in names)


def _walk(n: Node):
    st = [n]
    while st:
        x = st.pop()
        yield x
        st.extend(x.children)


