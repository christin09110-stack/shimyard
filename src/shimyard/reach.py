"""Which headers a file really sees: its own includes, the project headers they lead to, and what
QNX's system headers pull in themselves.

Rules of the form "`select()` used without <sys/select.h>" were checking the file's own #include
lines only. On QNX 8.0 `<sys/socket.h>` and `<sys/time.h>` include `<sys/select.h>`, and most
projects include system headers through one common project header, so those rules fired on code
that compiles (verify set 1: 15 of the 23 unconfirmed rule+file groups were PS210/PS211).
`data/qnx80_includers.json` is measured with qcc (`tools/sdk_includers.py`), not guessed.
Project #include lines are read with a regex and without evaluating #if, so the reach is an
over-estimate: it can silence a true finding behind `#ifdef HAVE_SYS_SELECT_H`, never add one.
"""
from __future__ import annotations

import json
import os
import re
from functools import lru_cache
from importlib import resources
from pathlib import Path

from .files import SKIP_DIRS

_INC = re.compile(rb'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.M)
_EXT = {".c", ".h", ".cc", ".cpp", ".cxx", ".hpp", ".hh", ".hxx", ".C", ".H", ".inl", ".ipp"}


@lru_cache(maxsize=1)
def qnx_includers() -> dict[str, frozenset]:
    raw = json.loads(resources.files("shimyard").joinpath("data/qnx80_includers.json").read_text())
    return {t: frozenset(v) for t, v in raw["includers"].items()}


def with_qnx_closure(headers: set[str]) -> set[str]:
    """Add each tracked header that a QNX system header in `headers` includes on its own."""
    return headers | {t for t, by in qnx_includers().items() if headers & by}


class ProjectIncludes:
    def __init__(self, root: Path, max_files: int = 20000):
        self.root = root
        self.incs: dict[str, list[tuple[bool, str]]] = {}
        self.by_name: dict[str, list[str]] = {}
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS and not d.startswith(".")]
            for fn in filenames:
                if Path(fn).suffix not in _EXT or len(self.incs) >= max_files:
                    continue
                p = Path(dirpath) / fn
                rel = p.relative_to(root).as_posix()
                try:
                    src = p.read_bytes()
                except OSError:
                    continue
                self.incs[rel] = [(m.group(1) == b"<", m.group(2).decode(errors="replace").strip())
                                  for m in _INC.finditer(src)]
                self.by_name.setdefault(fn, []).append(rel)
        self._memo: dict[str, frozenset] = {}

    def _resolve(self, frm: str, name: str) -> str | None:
        here = Path(frm).parent / name
        cand = os.path.normpath(here.as_posix())
        if cand in self.incs:
            return cand
        tail = "/" + name
        for rel in self.by_name.get(Path(name).name, []):
            if rel == name or rel.endswith(tail):
                return rel
        return None

    def reach(self, rel: str) -> frozenset:
        """System header names reachable from `rel` through project files (both include spellings)."""
        out: set[str] = set()
        seen, todo = {rel}, [rel]
        while todo:
            cur = todo.pop()
            if cur in self._memo and cur != rel:
                out |= self._memo[cur]
                continue
            for system, name in self.incs.get(cur, []):
                local = self._resolve(cur, name)
                if local is None:
                    out.add(name)
                elif local not in seen:
                    seen.add(local)
                    todo.append(local)
        res = frozenset(with_qnx_closure(out))
        self._memo[rel] = res
        return res
