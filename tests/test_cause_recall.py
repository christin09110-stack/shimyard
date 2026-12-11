"""Cause-level recall, the -D_QNX_SOURCE probe, the shared timerfd table, new rules."""
from shimyard.model import load_rules
from shimyard.verify_compile import Diag
from shimyard.verify_score import cause_of, judge, summarize

BY = {r.id: r for r in load_rules()}


def _f(rule, path, line, symbol):
    return {"rule": rule, "path": path, "line": line, "symbol": symbol, "severity": "warning",
            "feature_guarded": False}


def test_three_recall_measures_and_causes():
    items = [Diag("a.c", 1, "error", "'IMAXBEL' undeclared", "IMAXBEL", "compile", cleared=True),
             Diag("a.c", 2, "error", "'LOCK_EX' undeclared", "LOCK_EX", "compile", cleared=True),
             Diag("a.c", 3, "error", "'B230400' undeclared", "B230400", "compile"),
             Diag("a.c", 4, "error", "'CRTSCTS' undeclared", "CRTSCTS", "compile"),
             Diag("n.c", 5, "error", "undefined reference to `socket'", "socket", "link-needs-lib",
                  libs=["libsocket.so.4"]),
             Diag("n.c", 6, "error", "undefined reference to `bind'", "bind", "link-needs-lib",
                  libs=["libsocket.so.4"])]
    fs = [_f("PS227", "Makefile.am", 26, "-std=c99"), _f("PS224", "a.c", 4, "CRTSCTS"),
          {**_f("PS604", "n.c", 5, "socket"), "severity": "warning"}]
    judge(fs, items, BY, compiled={"a.c", "n.c"}, linked={"n.c"})
    s = summarize(fs, items, units=2, host_ok=2)
    # causes: strict ISO (2 errors, found), B230400 (missed), CRTSCTS (found), libsocket (2, found)
    assert s["causes"] == 4 and s["causes_found"] == 3 and s["cause_recall"] == 0.75
    assert s["found"] == 5 and s["line_found"] == 2          # only CRTSCTS and the socket call itself
    assert cause_of(items[0]) == cause_of(items[1]) and cause_of(items[4]) == cause_of(items[5])
    assert items[0].credit == {"PS227": "setting"} and items[3].credit == {"PS224": "line"}


def test_ps227_text_leads_with_qnx_source():
    fix = BY["PS227"].fix
    assert fix.index("_QNX_SOURCE") < fix.index("_POSIX_C_SOURCE") and "not enough" in fix


SDK = __import__("shimyard.sdk", fromlist=["find_sdk"]).find_sdk()
ISO = """#include <termios.h>
#include <sys/file.h>
#include <sys/time.h>
#include <time.h>
#include <limits.h>
#include <string.h>
int f(struct timeval *a, struct timeval *b, struct timeval *c){ timeradd(a, b, c); char p[PATH_MAX]; (void)p;
 return IMAXBEL + ONLRET + ONOCR + IXANY + LOCK_EX + CLOCK_MONOTONIC + (strdup("x") != 0); }
"""


def test_strict_iso_needs_qnx_source_not_posix():
    import pytest
    if SDK is None:
        pytest.skip("QNX SDP 8.0 not installed")
    base = ("-std=c99", "-Werror=implicit-function-declaration")
    assert SDK.compile_snippet(ISO, flags=base + ("-D_QNX_SOURCE",))[0]
    for d in ("-D_GNU_SOURCE", "-D_POSIX_C_SOURCE=200809L", "-D_XOPEN_SOURCE=700"):
        ok, diag = SDK.compile_snippet(ISO, flags=base + (d,))
        assert not ok and "IMAXBEL" in diag and "LOCK_EX" in diag, d
