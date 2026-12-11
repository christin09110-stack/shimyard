"""`shimyard verify`: parsing and matching without the SDK, and real qcc runs when it is installed."""
from pathlib import Path

import pytest

from shimyard import cli
from shimyard.model import load_rules
from shimyard.sdk import find_sdk
from shimyard.verify import judge, matches, summarize, verify
from shimyard.verify_build import configure_errors, parse_entry
from shimyard.verify_compile import Diag, parse_diags, strip_includes, symbol_of

RULES = load_rules()
BY = {r.id: r for r in RULES}
SDK = find_sdk()
needs_sdk = pytest.mark.skipif(SDK is None, reason="QNX SDP 8.0 not installed (set SHIMYARD_QNX_SDK or ~/qnx800)")


def test_parse_entry_strips_launcher_outputs_and_werror():
    u = parse_entry({"directory": "/b", "file": "/src/a.c",
                     "command": "ccache cc -I/src/inc -DX=1 -Werror -Werror=format -MD -MF a.d -o a.o -c /src/a.c"})
    assert u.lang == "c" and u.flags == ["-I/src/inc", "-DX=1"]
    assert parse_entry({"directory": "/b", "file": "x.cpp", "arguments": ["g++", "-c", "x.cpp"]}).lang == "c++"
    assert parse_entry({"directory": "/b", "file": "x.S", "command": "cc -c x.S"}) is None


def test_strip_includes_handles_joined_and_separate_forms():
    flags = ["-I/sdk/usr/include", "-isystem", "/sdk/usr/include", "-I/p/inc", "-DX"]
    assert strip_includes(flags, lambda d: d == "/sdk/usr/include") == ["-I/p/inc", "-DX"]


def test_parse_diags_moves_sdk_errors_to_the_project_include_line(tmp_path):
    root = tmp_path / "proj"
    (root / "src").mkdir(parents=True)
    out = ("In file included from src/a.c:7:\n"
           "/opt/qnx800/target/qnx/usr/include/x.h:3:1: error: conflicting types for 'strlcpy'\n"
           "src/a.c:12:5: error: implicit declaration of function 'epoll_create'\n"
           "src/a.c:2:10: fatal error: sys/epoll.h: No such file or directory\n"
           "src/a.c:12:5: note: something\n")
    ds = parse_diags(out, root, root)
    assert [(d.path, d.line, d.symbol, d.kind) for d in ds] == [
        ("src/a.c", 7, "strlcpy", "compile"), ("src/a.c", 12, "epoll_create", "compile"),
        ("src/a.c", 2, "sys/epoll.h", "header")]


def test_symbol_of():
    assert symbol_of("invalid use of undefined type 'struct epoll_event'") == "epoll_event"
    assert symbol_of("C++ shared or static library 'rt' not found") == "rt"


def test_configure_errors_from_meson_and_cmake(tmp_path):
    (tmp_path / "meson.build").write_text("")
    out = (f"{tmp_path}/meson.build:27:13: ERROR: C++ shared or static library 'rt' not found\n"
           "CMake Error at CMakeLists.txt:55 (find_package):\n  Could not find cJSON\n")
    errs = configure_errors(out, tmp_path, tmp_path)
    assert errs[0] == {"path": "meson.build", "line": 27, "message": "C++ shared or static library 'rt' not found"}
    assert errs[1]["path"] == "CMakeLists.txt" and errs[1]["line"] == 55 and "cJSON" in errs[1]["message"]


def _f(rule, path, line, symbol, severity="error"):
    return {"rule": rule, "path": path, "line": line, "symbol": symbol, "severity": severity,
            "feature_guarded": False}


def test_matching_and_statuses():
    items = [Diag("a.c", 3, "error", "sys/epoll.h: No such file or directory", "sys/epoll.h", "header"),
             Diag("inc/can.h", 49, "error", "linux/types.h: No such file or directory", "linux/types.h",
                  "header", via=[["b.c", 10]]),
             Diag("n.c", 5, "error", "undefined reference to 'socket'", "socket", "link-needs-lib",
                  libs=["libsocket.so"])]
    fs = [_f("PS101", "a.c", 3, "sys/epoll.h"), _f("PS111", "b.c", 10, "linux/can.h"),
          _f("PS604", "m.c", 1, "sendto", "warning"), _f("PS103", "a.c", 40, "eventfd"),
          _f("PS101", "other.c", 1, "epoll_wait"), _f("PS301", "a.c", 50, "__linux__", "warning")]
    assert matches(fs[0], items[0], None) and matches(fs[1], items[1], None)
    judge(fs, items, BY, compiled={"a.c", "b.c"}, linked={"n.c"})
    assert [f["status"] for f in fs] == ["confirmed", "confirmed", "confirmed", "not confirmed",
                                         "not compiled", "not checkable"]
    s = summarize(fs, items, units=2, host_ok=2)
    assert s["precision"] == 0.75 and s["recall"] == 1.0 and s["scored"]
    assert s["group_precision"] == 0.75 and s["groups_judged"] == 4


def test_verify_without_sdk_prints_how_to_install(monkeypatch, capsys, tmp_path):
    monkeypatch.setattr("shimyard.sdk.find_sdk", lambda: None)
    assert cli.main(["verify", str(tmp_path)]) == 2
    assert "QNX SDP 8.0" in capsys.readouterr().err


@needs_sdk
def test_verify_with_qcc_confirms_and_misses(tmp_path):
    root = tmp_path / "toy"
    root.mkdir()
    (root / "ev.c").write_text("#include <sys/epoll.h>\n#include <stdio.h>\n"
                               "int main(void) { return epoll_create(1); }\n")
    (root / "net.c").write_text("#include <sys/socket.h>\n#include <unistd.h>\n"
                                "int g(void) { return socket(0, 0, 0) + (int)vfork(); }\n")
    (root / "baud.c").write_text("#include <termios.h>\nint b(void) { return B921600; }\n")
    doc = verify(root, SDK, RULES, jobs=2)
    errs = {(e["path"], e["symbol"]): e for e in doc["compiler_errors"]}
    assert errs[("ev.c", "sys/epoll.h")]["found_by"] == ["PS101"]
    assert errs[("net.c", "socket")]["kind"] == "link-needs-lib" and errs[("net.c", "socket")]["found_by"] == ["PS604"]
    assert errs[("baud.c", "B921600")]["found_by"] == ["PS228"]    # a gap found by verify, then closed
    assert ("ev.c", "epoll_create") in errs and errs[("ev.c", "epoll_create")]["cascade_of"] == "sys/epoll.h"
    units = {u["source"]: u for u in doc["units"]}
    assert units["net.c"]["qcc_ok"]                                # vfork is an inline fork() wrapper on 8.0
    assert doc["summary"]["recall"] == 1.0 and doc["qcc"].startswith("12.2.0")


@needs_sdk
@pytest.mark.parametrize("lang", ["c", "c++"])
def test_compat_header_compiles_with_qcc(lang):
    from shimyard.shims import HEADER, compat_header
    ok, diag = SDK.compile_snippet(compat_header(set(HEADER)) + "\nint ps_main(void) { return 0; }\n",
                                   lang=lang, flags=("-Wall", "-Wno-cpp"))
    assert ok, diag
