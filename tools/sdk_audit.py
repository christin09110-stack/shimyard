"""Check every rule's factual claims against an installed QNX SDP 8.0 (headers, libraries, qcc).

    .venv/bin/python tools/sdk_audit.py                    # writes eval/sdk_audit.json
    .venv/bin/python tools/sdk_audit.py -o other.json --catalogue path/to/catalogue.yaml

What a rule claims is read from its catalogue entry:
  missing_symbols                      -> absent (no header declares it, or nothing links it)
  fix_symbols, fix_tokens               -> present (unless listed in sdk_optional: those come
                                          from an optional package or a qnx-ports library,
                                          so the base install should NOT have them)
  match.includes / include_notes keys   -> absent, unless listed in sdk_present
  match.calls / symbols / types         -> absent for the rules in MATCH_ABSENT (their message
                                          says QNX does not have the name), unless in sdk_present;
                                          other rules match names that exist, recorded as info
  calls_need_header / needs_include /
  calls_with_argc / calls_without       -> present (the rule is about how they are used)
plus the rule-level qcc snippets in SNIPPETS (arity, flags, link lines, struct fields).
Exit status 1 if any claim is contradicted, 3 (and nothing written) if a qcc probe fails
without a diagnostic about its code twice in a row, instead of reading that as "absent".
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "src"))
sys.path.insert(0, str(ROOT / "tools"))

from shimyard.model import load_rules  # noqa: E402
from shimyard.sdk import find_sdk  # noqa: E402
from sdk_probe import Probe, ProbeError  # noqa: E402

MATCH_ABSENT = {
    "PS101", "PS102", "PS103", "PS104", "PS105", "PS107", "PS108", "PS110", "PS111", "PS112",
    "PS113", "PS114", "PS115", "PS116", "PS117", "PS118", "PS119", "PS120", "PS123", "PS124",
    "PS125", "PS201", "PS202", "PS203", "PS205", "PS209", "PS214", "PS216", "PS217", "PS219",
    "PS221", "PS222", "PS224", "PS228", "PS231", "PS232", "PS233", "PS234", "PS235", "PS236", "PS238", "PS502", "PS505", "PS701", "PS702", "PS704", "PS705", "PS706", "PS708", "PS714",
}

# rule, what is checked, code, must it compile?, extra qcc flags, link?, libraries
SNIPPETS = [
    ("PS206", "makedev() takes (node, major, minor)",
     "#include <sys/types.h>\ndev_t d = makedev(0, 1, 2);\n", True, (), False, ()),
    ("PS206", "two-argument makedev() does not compile",
     "#include <sys/types.h>\ndev_t d = makedev(1, 2);\n", False, (), False, ()),
    ("PS207", "<malloc.h> already defines struct malloc_stats",
     "#include <malloc.h>\nstruct malloc_stats { int x; };\n", False, (), False, ()),
    ("PS208", "<stdlib.h> defines min() and max() in C",
     "#include <stdlib.h>\n#if !defined(min) || !defined(max)\n#error no\n#endif\n", True, (), False, ()),
    ("PS208", "redefining min() after <stdlib.h> is only a warning (compiles)",
     "#include <stdlib.h>\n#define min(a,b) ((a)<(b)?(a):(b))\nint f(void) { return min(1, 2); }\n", True, (), False, ()),
    ("PS210", "<sys/socket.h> brings select() and fd_set with it",
     "#include <sys/socket.h>\nint f(fd_set *s) { return select(0, s, 0, 0, 0); }\n", True,
     ("-Werror=implicit-function-declaration",), False, ()),
    ("PS227", "-std=c99 -D_GNU_SOURCE leaves strdup() undeclared",
     "#include <string.h>\nchar *f(void) { return strdup(\"a\"); }\n", False,
     ("-std=c99", "-D_GNU_SOURCE", "-Werror=implicit-function-declaration"), False, ()),
    ("PS227", "-std=c99 -D_QNX_SOURCE declares strdup()",
     "#include <string.h>\nchar *f(void) { return strdup(\"a\"); }\n", True,
     ("-std=c99", "-D_QNX_SOURCE", "-Werror=implicit-function-declaration"), False, ()),
    ("PS227", "-std=c99 -D_POSIX_C_SOURCE=200809L declares strdup()",
     "#include <string.h>\nchar *f(void) { return strdup(\"a\"); }\n", True,
     ("-std=c99", "-D_POSIX_C_SOURCE=200809L", "-Werror=implicit-function-declaration"), False, ()),
    ("PS228", "B230400 is not defined",
     "#include <termios.h>\nint b = B230400;\n", False, (), False, ()),
    ("PS228", "cfsetospeed() takes the plain rate",
     "#include <termios.h>\nint f(struct termios *t) { return cfsetospeed(t, 230400); }\n", True, (), False, ()),
    ("PS214", "PATH_MAX comes from <limits.h>",
     "#include <limits.h>\nint p = PATH_MAX;\n", True, (), False, ()),
    ("PS217", "IOV_MAX is not defined by <limits.h>",
     "#include <limits.h>\nint p = IOV_MAX;\n", False, (), False, ()),
    ("PS603", "-std=c90 fails at #include <stdlib.h>",
     "#include <stdlib.h>\nint main(void) { return 0; }\n", False, ("-std=c90",), False, ()),
    ("PS603", "-std=gnu89 builds the same file (GNU C90 has inline)",
     "#include <stdlib.h>\nint main(void) { return 0; }\n", True, ("-std=gnu89",), False, ()),
    ("PS603", "-std=c99 builds the same file",
     "#include <stdlib.h>\nint main(void) { return 0; }\n", True, ("-std=c99",), False, ()),
    ("PS611", "-fsplit-stack is rejected",
     "int main(void) { return 0; }\n", False, ("-fsplit-stack",), True, ()),
    ("PS703", "struct qtime_entry has no nsec field",
     "#include <sys/syspage.h>\nunsigned long f(void) { return SYSPAGE_ENTRY(qtime)->nsec; }\n",
     False, (), False, ()),
    ("PS704", "SYSPAGE_ENTRY(cpuinfo) is the 8.0 spelling",
     "#include <sys/syspage.h>\nvoid *f(void) { return SYSPAGE_ENTRY(cpuinfo); }\n", True, (), False, ()),
    ("PS604", "socket() does not link from libc alone",
     "#include <sys/socket.h>\nint main(void) { return socket(0, 0, 0); }\n", False, (), True, ()),
    ("PS604", "socket() links with -lsocket",
     "#include <sys/socket.h>\nint main(void) { return socket(0, 0, 0); }\n", True, (), True, ("socket",)),
    ("PS605", "regcomp() does not link from libc alone",
     "#include <regex.h>\nint main(void) { regex_t r; return regcomp(&r, \"a\", 0); }\n", False, (), True, ()),
    ("PS605", "regcomp() links with -lregex",
     "#include <regex.h>\nint main(void) { regex_t r; return regcomp(&r, \"a\", 0); }\n", True, (), True, ("regex",)),
    ("PS606", "inotify_init() does not link from libc alone",
     "#include <sys/inotify.h>\nint main(void) { return inotify_init(); }\n", False, (), True, ()),
    ("PS606", "inotify_init() links with -lfsnotify",
     "#include <sys/inotify.h>\nint main(void) { return inotify_init(); }\n", True, (), True, ("fsnotify",)),
    ("PS223", "<unistd.h> declares unsigned delay(unsigned): a void delay(long) clashes",
     "#include <unistd.h>\nvoid delay(long ms);\n", False, (), False, ()),
    ("PS223", "QNX's own delay() signature compiles",
     "#include <unistd.h>\nunsigned delay(unsigned int ms);\n", True, (), False, ()),
    ("PS224", "IHFLOW and OHFLOW replace CRTSCTS",
     "#include <termios.h>\ntcflag_t f = IHFLOW | OHFLOW;\n", True, (), False, ()),
    ("PS225", "PATH_MAX is not visible from <stdio.h>, <unistd.h>, <dirent.h> alone",
     "#include <stdio.h>\n#include <unistd.h>\n#include <dirent.h>\nint p = PATH_MAX;\n", False, (), False, ()),
    ("PS225", "<sys/param.h> reaches PATH_MAX",
     "#include <sys/param.h>\nint p = PATH_MAX;\n", True, (), False, ()),
    ("PS226", "<sys/param.h> has no MAX()",
     "#include <sys/param.h>\n#ifndef MAX\n#error no MAX\n#endif\n", False, (), False, ()),
    ("PS613", "clock_gettime, timer_create, shm_open, mq_open link from libc alone",
     "#include <time.h>\n#include <signal.h>\n#include <sys/mman.h>\n#include <mqueue.h>\n#include <fcntl.h>\n"
     "int main(void) { struct timespec t; timer_t id; clock_gettime(CLOCK_MONOTONIC, &t);\n"
     " timer_create(CLOCK_MONOTONIC, 0, &id); return shm_open(\"/x\", O_RDONLY, 0) + (int)mq_open(\"/q\", O_RDONLY); }\n",
     True, (), True, ()),
    ("PS227", "-std=c99 -D_POSIX_C_SOURCE=200809L still hides IMAXBEL, LOCK_EX, timeradd",
     "#include <termios.h>\n#include <sys/file.h>\n#include <sys/time.h>\n"
     "int f(struct timeval *a) { timeradd(a, a, a); return IMAXBEL + LOCK_EX; }\n", False,
     ("-std=c99", "-D_POSIX_C_SOURCE=200809L", "-Werror=implicit-function-declaration"), False, ()),
    ("PS227", "-std=c99 -D_QNX_SOURCE declares IMAXBEL, LOCK_EX, timeradd",
     "#include <termios.h>\n#include <sys/file.h>\n#include <sys/time.h>\n"
     "int f(struct timeval *a) { timeradd(a, a, a); return IMAXBEL + LOCK_EX; }\n", True,
     ("-std=c99", "-D_QNX_SOURCE", "-Werror=implicit-function-declaration"), False, ()),
    ("PS229", "struct itimerspec starts with it_value (Linux: it_interval)",
     "#include <stddef.h>\n#include <time.h>\n_Static_assert(offsetof(struct itimerspec, it_value) == 0, \"order\");\n",
     True, (), False, ()),
    ("PS230", "struct ifreq has ifr_index",
     "#include <net/if.h>\nint f(struct ifreq *r) { return r->ifr_index; }\n", True, (), False, ()),
    ("PS230", "struct ifreq has no ifr_ifindex",
     "#include <net/if.h>\nint f(struct ifreq *r) { return r->ifr_ifindex; }\n", False, (), False, ()),
    ("PS236", "bzero, bcopy, bcmp, index do not link from libc",
     "void bzero(void *, unsigned long); int bcmp(const void *, const void *, unsigned long);\n"
     "int main(void) { char b[4]; bzero(b, 4); return bcmp(b, b, 1); }\n", False, ("-fno-builtin",), True, ()),
    ("PS237", "FASYNC comes only with <unix.h>",
     "#include <fcntl.h>\nint a = FASYNC;\n", False, (), False, ()),
    ("PS237", "<unix.h> defines FASYNC",
     "#include <fcntl.h>\n#include <unix.h>\nint a = FASYNC;\n", True, (), False, ()),
    ("PS238", "<netinet/in.h> gives IPV6_JOIN_GROUP and IPV6_LEAVE_GROUP (from netinet6/in6.h)",
     "#include <netinet/in.h>\nint a = IPV6_JOIN_GROUP + IPV6_LEAVE_GROUP;\n", True, (), False, ()),
    ("PS205", "__builtin_bswap32 is available",
     "unsigned f(unsigned x) { return __builtin_bswap32(x); }\n", True, (), False, ()),
]
LIBRARIES = [("PS610", lib, "absent") for lib in ("anl", "cap", "systemd", "udev", "aio", "numa")] + [
    ("PS613", "rt", "absent"),
    ("PS604", "socket", "present"), ("PS605", "regex", "present"), ("PS606", "fsnotify", "present")]


def claims_for(r) -> list[dict]:
    m, out = r.match or {}, []
    present, optional = set(r.sdk_present), set(r.sdk_optional)

    def add(kind, name, expect, source):
        if "*" in name or not name:
            return
        if name in optional:
            expect = "optional"
        elif name in present:
            expect = "present"
        out.append({"rule": r.id, "kind": kind, "name": name, "expect": expect, "source": source})

    for h in m.get("includes", []) or []:
        add("header", h, "absent", "match.includes")
    for h in (r.include_notes or {}):
        if h.endswith(".h"):
            add("header", h, "absent", "include_notes")
    matched = "absent" if r.id in MATCH_ABSENT else "info"
    for n in m.get("calls", []) or []:
        add("func", n, matched, "match.calls")
    for n in m.get("symbols", []) or []:
        add("macro", n, matched, "match.symbols")
    for n in m.get("types", []) or []:
        add("type", n, matched, "match.types")
    for n in r.missing_symbols:
        add("func", n, "absent", "missing_symbols")
    for key in ("calls_need_header", "needs_include"):
        spec = m.get(key) or {}
        for n in spec.get("calls", []):
            add("func", n, "present", key)
        if spec.get("header"):
            add("header", spec["header"], "present", key)
    for n in (m.get("calls_with_argc") or {}):
        add("func", n, "present", "calls_with_argc")
    for n in (m.get("calls_without") or {}).get("calls", []):
        add("func", n, "present", "calls_without")
    for n in r.fix_symbols:
        add("any", n, "present", "fix_symbols")
    for t in r.fix_tokens:
        if t.endswith(".h"):
            add("header", t, "present", "fix_tokens")
        elif t.isidentifier() and not t.startswith("__builtin"):
            add("any", t, "present", "fix_tokens")
    return out


def judge(c: dict, fact: dict) -> str:
    st, exp = fact["status"], c["expect"]
    if exp == "info":
        return "info"
    if exp in ("absent", "optional"):
        return "contradicted" if st == "present" else "confirmed"
    return "confirmed" if st == "present" else "contradicted"


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("-o", "--output", default=str(ROOT / "eval/sdk_audit.json"))
    ap.add_argument("--catalogue")
    a = ap.parse_args(argv)
    sdk = find_sdk()
    if sdk is None:
        sys.stderr.write("QNX SDP 8.0 not found (set SHIMYARD_QNX_SDK or install ~/qnx800)\n")
        return 2
    rules = load_rules(a.catalogue)
    claims = [c for r in rules for c in claims_for(r)]
    probe = Probe(sdk)
    try:
        return _audit(a, sdk, rules, claims, probe)
    except ProbeError as e:
        sys.stderr.write(f"sdk_audit: PROBE ERROR, no verdicts written: {e}\n")
        return 3


def _audit(a, sdk, rules, claims, probe) -> int:
    probe.index_headers({c["name"] for c in claims if c["kind"] != "header"})
    probe.exports()
    look = {"header": probe.header, "func": probe.func, "macro": probe.macro, "type": probe.type,
            "any": probe.any_kind}
    for c in claims:
        c["sdk"] = look[c["kind"]](c["name"])
        c["verdict"] = judge(c, c["sdk"])
    for rid, what, code, must, flags, link, libs in SNIPPETS:
        res = probe.snippet(code, flags, link, libs)
        claims.append({"rule": rid, "kind": "snippet", "name": what, "expect": "compiles" if must else "fails",
                       "code": code, "flags": list(flags), "libs": list(libs), "link": link, "sdk": res,
                       "verdict": "confirmed" if res["compiles"] == must else "contradicted"})
    for rid, lib, expect in LIBRARIES:
        res = probe.library(lib)
        claims.append({"rule": rid, "kind": "library", "name": lib, "expect": expect, "sdk": res,
                       "verdict": "confirmed" if res["status"] == expect else "contradicted"})

    per_rule = {}
    for r in rules:
        mine = [c for c in claims if c["rule"] == r.id]
        bad = [c["name"] for c in mine if c["verdict"] == "contradicted"]
        checked = [c for c in mine if c["verdict"] != "info"]
        per_rule[r.id] = {"title": r.title, "checked": len(checked), "contradicted": bad,
                          "status": "contradicted" if bad else ("confirmed" if checked else "not checkable")}
    summary = {s: sum(1 for v in per_rule.values() if v["status"] == s)
               for s in ("confirmed", "contradicted", "not checkable")}
    summary["claims"] = sum(1 for c in claims if c["verdict"] != "info")
    summary["contradicted_claims"] = sum(1 for c in claims if c["verdict"] == "contradicted")
    summary["probe_retries"] = len(probe.probe_failures)
    base = str(sdk.base).replace(str(Path.home()), "~")
    doc = {"sdk": {"base": base, "qcc": sdk.version("x86_64"), "arch": "x86_64",
                   "headers": "$QNX_TARGET/usr/include", "libraries": "$QNX_TARGET/x86_64/{lib,usr/lib}"},
           "summary": summary, "rules": per_rule, "claims": claims}
    Path(a.output).write_text(json.dumps(doc, indent=1) + "\n")
    print(f"{len(rules)} rules: {summary['confirmed']} confirmed, {summary['contradicted']} contradicted, "
          f"{summary['not checkable']} not checkable by headers/libraries "
          f"({summary['claims']} claims, {summary['contradicted_claims']} contradicted) -> {a.output}")
    for rid, v in per_rule.items():
        if v["contradicted"]:
            print(f"  {rid} {v['title']}: {', '.join(v['contradicted'])}")
    return 1 if summary["contradicted"] else 0


if __name__ == "__main__":
    sys.exit(main())
