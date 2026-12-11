"""Minimal unified-diff parser used by the corpus tools.

Kept separate from the scanner: it only has to read the patches in
qnx-ports/aports, which are ordinary `diff -u` / `git diff` output.
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field

HUNK_RE = re.compile(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")


@dataclass
class Hunk:
    old_start: int
    old_len: int
    new_start: int
    new_len: int
    lines: list[str] = field(default_factory=list)  # raw lines incl. ' ', '-', '+'

    @property
    def removed(self) -> list[str]:
        return [l[1:] for l in self.lines if l.startswith("-")]

    @property
    def added(self) -> list[str]:
        return [l[1:] for l in self.lines if l.startswith("+")]

    @property
    def preimage(self) -> list[str]:
        """Lines as they appear in the unpatched file (context + removed)."""
        return [l[1:] for l in self.lines if l[:1] in (" ", "-")]

    def changed_old_lines(self) -> list[int]:
        """Old-file line numbers that the hunk removes, plus the line an
        insertion sits after (so pure insertions still map to a location)."""
        out: list[int] = []
        ln = self.old_start
        for l in self.lines:
            tag = l[:1]
            if tag == " ":
                ln += 1
            elif tag == "-":
                out.append(ln)
                ln += 1
            elif tag == "+":
                # an insertion sits between old lines ln-1 and ln
                out.append(max(ln - 1, 1))
                out.append(ln)
        return sorted(set(out))


@dataclass
class FilePatch:
    old_path: str
    new_path: str
    hunks: list[Hunk] = field(default_factory=list)

    @property
    def path(self) -> str:
        p = self.old_path if self.old_path != "/dev/null" else self.new_path
        return p

    @property
    def is_new_file(self) -> bool:
        return self.old_path == "/dev/null"


def _clean_path(p: str) -> str:
    p = p.strip().split("\t")[0].strip()
    if p.startswith('"') and p.endswith('"'):
        p = p[1:-1]
    return p


def parse_patch(text: str) -> list[FilePatch]:
    files: list[FilePatch] = []
    cur: FilePatch | None = None
    hunk: Hunk | None = None
    lines = text.splitlines()
    i = 0
    remaining_old = remaining_new = 0
    while i < len(lines):
        line = lines[i]
        if hunk is not None and (remaining_old > 0 or remaining_new > 0):
            tag = line[:1]
            if tag in (" ", "-", "+") or line == "":
                if line == "":
                    line = " "
                    tag = " "
                hunk.lines.append(line)
                if tag in (" ", "-"):
                    remaining_old -= 1
                if tag in (" ", "+"):
                    remaining_new -= 1
                i += 1
                continue
            if line.startswith("\\"):
                i += 1
                continue
            hunk = None
        if line.startswith("--- ") and i + 1 < len(lines) and lines[i + 1].startswith("+++ "):
            cur = FilePatch(_clean_path(line[4:]), _clean_path(lines[i + 1][4:]))
            files.append(cur)
            i += 2
            continue
        m = HUNK_RE.match(line)
        if m and cur is not None:
            old_len = int(m.group(2)) if m.group(2) is not None else 1
            new_len = int(m.group(4)) if m.group(4) is not None else 1
            hunk = Hunk(int(m.group(1)), old_len, int(m.group(3)), new_len)
            cur.hunks.append(hunk)
            remaining_old, remaining_new = old_len, new_len
            i += 1
            continue
        i += 1
    return files


def strip_components(path: str, n: int = 1) -> str:
    parts = path.split("/")
    return "/".join(parts[n:]) if len(parts) > n else path
