"""Ground-truth lookups against an installed QNX SDP 8.0: headers, library exports, qcc probes.

Each lookup answers one question with evidence a reader can repeat:
  header(h)    does `#include <h>` compile with qcc?
  func(name)   which header declares it (a qcc probe takes its address) and which libraries
               export it (ntox86_64-nm -D over every target library)?
  macro(name)  is it a macro or an enum constant after including the headers that mention it?
  type(name)   is `struct name` or the typedef `name` complete after including those headers?
Status values: present, declared-only (compiles, nothing links it), library-only (a library
exports it, no header declares it), absent.
"""
from __future__ import annotations

import re
from functools import lru_cache

from shimyard.sdk import library_exports

IDENT = re.compile(r"[A-Za-z_]\w*")
# headers that are not part of the C/POSIX/QNX system API a ported program would include
SKIP_DIRS = ("c++/", "CL/", "GLES", "EGL/", "VG/", "KHR/", "valgrind/", "python3", "devs/")
# configure-generated config headers of packages the SDK bundles (ncurses_cfg.h has
# `#define vfork fork`): they describe how that package was built, not the system API
SKIP_FILES = ("ncurses_cfg.h", "expat_config.h", "jconfig.h")
# what portable code includes; tried before other headers that mention a name
STANDARD = ("unistd.h", "stdlib.h", "stdio.h", "string.h", "strings.h", "signal.h", "time.h", "fcntl.h",
            "errno.h", "limits.h", "pthread.h", "sched.h", "termios.h", "dirent.h", "locale.h", "malloc.h",
            "sys/types.h", "sys/stat.h", "sys/time.h", "sys/mman.h", "sys/socket.h", "sys/uio.h",
            "sys/resource.h", "sys/wait.h", "sys/select.h", "netinet/in.h", "arpa/inet.h", "netdb.h")


# a failed compile counts as an answer only if the compiler said why, about the code
REAL_FAILURE = re.compile(r"(^|\n)[^\n]*:\d+(:\d+)?: (fatal )?error|undefined reference|"
                          r"(^|\n)(cc1|cc1plus|qcc|gcc|cc): (fatal )?error|ld returned 1 exit status|"
                          r"unrecognized command[- ]line option")


class ProbeError(RuntimeError):
    """qcc failed without a diagnostic about the probe (killed, out of resources, broken env)."""


class Probe:
    def __init__(self, sdk, arch: str = "x86_64", retries: int = 1):
        self.sdk, self.arch, self.retries = sdk, arch, retries
        self.probe_failures: list[str] = []   # transient failures that a retry answered
        self._ident_files: dict[str, list[str]] = {}
        self._exports: dict[str, list[str]] | None = None

    # ---------------------------------------------------------------- indexes
    def index_headers(self, wanted: set[str]) -> None:
        """Map each wanted identifier to the system headers that mention it (one pass)."""
        inc = self.sdk.include
        found: dict[str, list[str]] = {w: [] for w in wanted}
        for p in sorted(inc.rglob("*")):
            rel = str(p.relative_to(inc))
            if (not p.is_file() or p.suffix not in ("", ".h") or rel.startswith(SKIP_DIRS)
                    or p.name in SKIP_FILES):
                continue
            try:
                toks = set(IDENT.findall(p.read_text(errors="replace")))
            except OSError:
                continue
            for w in toks & wanted:
                found[w].append(rel)
        self._ident_files = found

    def exports(self) -> dict[str, list[str]]:
        """symbol -> libraries that define it (shared objects; static archives with no .so)."""
        if self._exports is None:
            self._exports = library_exports(self.sdk, self.arch)
        return self._exports

    def mentioned_in(self, name: str) -> list[str]:
        files = self._ident_files.get(name, [])
        return sorted(files, key=lambda f: (f not in STANDARD, f.count("/") > 1,
                                            not f.startswith(("sys/", "net")), len(f), f))

    # ---------------------------------------------------------------- probes
    def _compile(self, code: str, **kw) -> tuple[bool, str]:
        """compile_snippet, but a failure with no diagnostic about the code is retried and then
        raises ProbeError instead of being read as "absent" (a flaky audit run)."""
        for attempt in range(self.retries + 1):
            try:
                ok, diag = self.sdk.compile_snippet(code, arch=self.arch, **kw)
            except Exception as e:  # noqa: BLE001  (timeout, OSError from fork/exec)
                ok, diag = False, f"{type(e).__name__}: {e}"
                real = False
            else:
                real = ok or bool(REAL_FAILURE.search(diag))
            if real:
                if attempt:
                    self.probe_failures.append(code.splitlines()[0][:80])
                return ok, diag
        raise ProbeError(f"qcc gave no diagnostic for a failed probe after {self.retries + 1} tries:\n"
                         f"--- code ---\n{code}--- output ---\n{diag.strip()[:600]}")

    def _ok(self, code: str, **kw) -> bool:
        return self._compile(code, **kw)[0]

    @lru_cache(maxsize=None)
    def header(self, h: str) -> dict:
        ok, diag = self._compile(f"#include <{h}>\nint ps_probe;\n")
        return {"exists": (self.sdk.include / h).is_file(), "status": "present" if ok else "absent",
                "error": "" if ok else first_error(diag)}

    def _contexts(self, name: str) -> list[str]:
        """Include blocks to test the name in: each mentioning header alone, then all together
        (for names a header only declares when another header came first)."""
        hs = [h for h in self.mentioned_in(name) if self.header(h)["status"] == "present"]
        if not hs:
            return []
        blocks = [f"#include <{h}>\n" for h in hs[:12]]
        together = "".join(f"#include <{h}>\n" for h in hs)
        if len(hs) > 1 and self._ok(together + "int ps_probe;\n"):
            blocks.append(together)
        # names in internal headers that only compile via a standard one (_SC_IOV_MAX lives in
        # <confname.h>, which <unistd.h> includes): try what portable code includes
        blocks.append("".join(f"#include <{h}>\n" for h in STANDARD if self.header(h)["status"] == "present"))
        return blocks

    def _first(self, name: str, tests) -> tuple[str | None, str | None]:
        for inc in self._contexts(name):
            for label, body in tests:
                if self._ok(inc + body):
                    hdrs = re.findall(r"<([^>]+)>", inc)
                    return (hdrs[0] if len(hdrs) == 1 else "+".join(hdrs[:3]) + ("..." if len(hdrs) > 3 else "")), label
        return None, None

    @lru_cache(maxsize=None)
    def func(self, name: str) -> dict:
        exp = self.exports().get(name, [])
        where, how = self._first(name, [
            ("function", f"void *ps_probe(void) {{ return (void *)&{name}; }}\n"),
            ("macro", f"#ifndef {name}\n#error absent\n#endif\n")])
        if where and not exp and how == "function":
            # declared and also a macro (htole16 in <net/netbyte.h>): the macro is what code uses
            if self._first(name, [("macro", f"#ifndef {name}\n#error absent\n#endif\n")])[0]:
                how = "macro"
        if where and not exp and how == "function" and self._links(name):
            how = "inline"  # a static inline definition in the header (vfork in <sys/process.h>)
        if where and (exp or how in ("macro", "inline")):
            status = "present"
        elif where:
            status = "declared-only"
        elif exp:
            status = "library-only"
        else:
            status = "absent"
        return {"status": status, "declared_in": where, "as": how, "exported_by": exp,
                "mentioned_in": self.mentioned_in(name)[:4]}

    def _links(self, name: str) -> bool:
        for inc in self._contexts(name):
            code = inc + f"int main(void) {{ void *p = (void *)&{name}; return p == 0; }}\n"
            if self._ok(code, link=True):
                return True
        return False

    @lru_cache(maxsize=None)
    def macro(self, name: str) -> dict:
        where, how = self._first(name, [("macro", f"#ifndef {name}\n#error absent\n#endif\n"),
                                        ("constant", f"long ps_probe = (long)({name});\n")])
        return {"status": "present" if where else "absent", "defined_in": where, "as": how,
                "mentioned_in": self.mentioned_in(name)[:4]}

    @lru_cache(maxsize=None)
    def type(self, name: str) -> dict:
        where, how = self._first(name, [("struct", f"unsigned long ps_probe = sizeof(struct {name});\n"),
                                        ("typedef", f"unsigned long ps_probe = sizeof({name});\n")])
        return {"status": "present" if where else "absent", "defined_in": where, "as": how,
                "mentioned_in": self.mentioned_in(name)[:4]}

    def any_kind(self, name: str) -> dict:
        """For fix names that may be a function, a macro or a type."""
        f = self.func(name)
        if f["status"] == "present":
            return f
        for other in (self.macro(name), self.type(name)):
            if other["status"] == "present":
                return other
        return f

    def library(self, lib: str) -> dict:
        hits = []
        for d in self.sdk.libdirs(self.arch):
            hits += [str(p.relative_to(self.sdk.target)) for p in (d / f"lib{lib}.so", d / f"lib{lib}.a")
                     if p.exists()]
        return {"status": "present" if hits else "absent", "files": sorted(hits)}

    def snippet(self, code: str, flags: tuple = (), link: bool = False, libs: tuple = ()) -> dict:
        ok, diag = self._compile(code, flags=flags, link=link, libs=libs)
        return {"compiles": ok, "error": "" if ok else first_error(diag)}


def first_error(diag: str) -> str:
    for ln in diag.splitlines():
        if "error" in ln.lower() or "undefined reference" in ln:
            return ln.strip()[:240]
    return diag.strip().splitlines()[0][:240] if diag.strip() else ""
