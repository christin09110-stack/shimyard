"""Rules, configured scan, configured scan, verify scoring (runtime, optional bucket, strict matching,
baseline gate, configure diff), autotools compile lines."""
from pathlib import Path

import pytest

from shimyard.config import build_config, parse_config_header, parse_dm
from shimyard.model import load_rules
from shimyard.ppeval import Config
from shimyard.scanner import scan
from shimyard.verify_autotools import compile_entries
from shimyard.verify_build import _norm
from shimyard.verify_compile import Diag
from shimyard.verify_score import judge, matches, summarize

RULES = load_rules()
BY = {r.id: r for r in RULES}

NEW = [
    ("PS222", "a.c", "#include <sys/errno.h>", "#include <errno.h>"),
    ("PS223", "a.c", "#include <unistd.h>\nvoid delay(long ms);", "#include <unistd.h>\nunsigned delay(unsigned int ms);"),
    ("PS223", "b.c", "static void delay(int ms) { (void)ms; }", "static void delay_ms(int ms) { (void)ms; }"),
    ("PS224", "a.c", "void f(struct termios *t){ t->c_cflag |= CRTSCTS; }",
     "void f(struct termios *t){\n#ifdef CRTSCTS\n t->c_cflag |= CRTSCTS;\n#endif\n}"),
    ("PS225", "a.c", "#include <stdio.h>\nchar p[PATH_MAX];", "#include <limits.h>\nchar p[PATH_MAX];"),
    ("PS226", "a.c", "#include <sys/param.h>\nint f(int a, int b){ return MAX(a, b); }",
     "#define MAX(a,b) ((a)>(b)?(a):(b))\nint f(int a, int b){ return MAX(a, b); }"),
    ("PS613", "meson.build", "dep_rt = cc.find_library('rt')", "dep_rt = cc.find_library('rt', required : false)"),
    ("PS613", "CMakeLists.txt", "target_link_libraries(app pthread rt)", "target_link_libraries(app pthread)"),
]


def _scan_one(tmp_path, name, text, **kw):
    d = tmp_path / "p"
    d.mkdir(exist_ok=True)
    for f in d.iterdir():
        f.unlink()
    (d / name).write_text(text + "\n")
    return {f.rule for f in scan(d, RULES, **kw).findings}


@pytest.mark.parametrize("rid,name,fires,silent", NEW)
def test_new_rule_fires_and_stays_silent(tmp_path, rid, name, fires, silent):
    assert rid in _scan_one(tmp_path, name, fires)
    assert rid not in _scan_one(tmp_path, name, silent)


def test_project_define_elsewhere_silences_min_max(tmp_path):
    d = tmp_path / "p"
    d.mkdir()
    (d / "util.h").write_text("#define MAX(a,b) ((a)>(b)?(a):(b))\n")
    (d / "a.c").write_text('#include "util.h"\nint f(int a, int b){ return MAX(a, b); }\n')
    assert "PS226" not in {f.rule for f in scan(d, RULES).findings}


SRC = ("#include <stdio.h>\n#ifdef HAVE_SYS_EPOLL_H\n#include <sys/epoll.h>\n#endif\n"
       "#if defined(__linux__)\nint y;\n#elif defined(NNG_POLLQ_POLL)\nint x;\n#else\n#error No suitable poller\n#endif\n"
       "#ifdef USE_INOTIFY\n#include <sys/inotify.h>\n#endif\n")


def test_unconfigured_scan_reports_guarded_code(tmp_path):
    rules = _scan_one(tmp_path, "a.c", SRC)
    assert {"PS302"} <= rules


def test_configured_scan_uses_the_real_macros(tmp_path):
    cfg = Config(defined={"NNG_POLLQ_POLL": "1"}, complete=True)
    rules = _scan_one(tmp_path, "a.c", SRC, file_configs={"a.c": cfg})
    assert "PS302" not in rules and "PS101" not in rules and "PS106" not in rules


def test_config_header_undef_is_false_and_include_guards_survive(tmp_path):
    h = tmp_path / "config.h"
    h.write_text("#define HAVE_POLL 1\n/* #undef USE_INOTIFY */\n")
    d, u = parse_config_header(h)
    assert d == {"HAVE_POLL": "1"} and u == {"USE_INOTIFY"}
    cfg = build_config(None, ["NNG_POLLQ_POLL"], [str(h)])
    assert "PS106" not in _scan_one(tmp_path, "a.c", SRC, config=cfg)
    # a complete config must not kill code under a project's own include guard
    guarded = "#ifndef A_H\n#define A_H\n#include <sys/timerfd.h>\n#endif\n"
    assert "PS104" in _scan_one(tmp_path, "a.h", guarded, config=Config(defined={"A_H": ""}, complete=True))


def test_parse_dm():
    assert parse_dm("#define __QNX__ 800\n#define F(x) x\n#define E\n") == {"__QNX__": "800", "F": "x", "E": ""}


def _f(rule, path, line, symbol, optional=False, severity="error"):
    return {"rule": rule, "path": path, "line": line, "symbol": symbol, "severity": severity,
            "feature_guarded": optional}


def test_strict_matching_drops_proximity_and_scores_runtime_and_optional_apart():
    items = [Diag("a.c", 8, "error", "endian.h: No such file or directory", "endian.h", "header"),
             Diag("a.c", 30, "error", "'CRTSCTS' undeclared", "CRTSCTS")]
    fs = [_f("PS101", "a.c", 10, "sys/epoll.h"),          # 2 lines from the endian.h error
          _f("PS224", "a.c", 30, "CRTSCTS"),
          _f("PS121", "a.c", 40, "sockaddr_can", severity="warning"),
          _f("PS104", "a.c", 50, "timerfd_create", optional=True)]
    assert matches(fs[0], items[0], None, proximity=True) and not matches(fs[0], items[0], None)
    judge(fs, items, BY, compiled={"a.c"}, linked=set())
    assert [f["status"] for f in fs] == ["not confirmed", "confirmed", "runtime", "not confirmed"]
    s = summarize(fs, items, units=10, host_ok=10)
    assert s["judged"] == 2 and s["precision"] == 0.5 and s["optional"]["judged"] == 1
    assert s["runtime"] == 1 and s["recall"] == 0.5


def test_no_scores_when_the_host_baseline_is_broken():
    s = summarize([], [], units=18, host_ok=1)
    assert not s["scored"] and "1 of 18" in s["warning"]


def test_configure_messages_compare_without_paths():
    assert _norm("Problem encountered: Lua could not be found! /usr/lib") == _norm("Problem encountered:  Lua could not be found!")


def test_make_n_lines_become_compile_entries(tmp_path):
    (tmp_path / "x.c").write_text("")
    out = (f"make[1]: Entering directory '{tmp_path}'\n"
           "/bin/bash ../libtool --tag=CC --mode=compile x86_64-pc-nto-qnx8.0.0-gcc -DHAVE_CONFIG_H -I. \\\n"
           "  -g -O2 -MT x.lo -MD -MP -MF .deps/x.Tpo -c -o x.lo `test -f 'x.c' || echo '../src/'`x.c\n"
           "mv -f .deps/x.Tpo .deps/x.Plo\n"
           "make[1]: Leaving directory 'x'\n")
    e = compile_entries(out, {"x86_64-pc-nto-qnx8.0.0-gcc"})
    assert len(e) == 1 and e[0]["file"] == "x.c" and e[0]["directory"] == str(tmp_path)
    assert "-DHAVE_CONFIG_H" in e[0]["arguments"] and e[0]["arguments"][0].endswith("gcc")


SDK = __import__("shimyard.sdk", fromlist=["find_sdk"]).find_sdk()
needs_sdk = pytest.mark.skipif(SDK is None, reason="QNX SDP 8.0 not installed")
SHIMS = Path(__file__).resolve().parent.parent / "src/shimyard/data/shims"
EXAMPLE = Path(__file__).resolve().parent.parent / "examples/timerfd_poll.c"


@needs_sdk
@pytest.mark.parametrize("lang", ["c", "c++"])
def test_timerfd_shim_links_with_qcc(lang):
    ok, diag = SDK.compile_snippet(EXAMPLE.read_text(), lang=lang, link=True,
                                   flags=("-Wall", "-Wextra", "-Werror", f"-I{SHIMS}",
                                          str(SHIMS / "qnx_timerfd.c"), "-Wl,--wrap=read,--wrap=close"))
    assert ok, diag


@needs_sdk
@pytest.mark.parametrize("flags", [("-Wl,--wrap=read,--wrap=close",), ("-DUSE_API",)])
def test_timerfd_target_test_links_with_qcc(flags):
    # data/shims/timerfd_test.c is the on-target check (tools/shim_checks_on_qnx.sh runs it)
    test = SHIMS / "timerfd_test.c"
    ok, diag = SDK.compile_snippet(test.read_text(), lang="c", link=True,
                                   flags=("-Wall", "-Wextra", "-Werror", f"-I{SHIMS}",
                                          str(SHIMS / "qnx_timerfd.c"), *flags))
    assert ok, diag


@needs_sdk
def test_serial_shim_and_compat_header_compile_with_qcc(tmp_path):
    from shimyard.shims import HEADER, compat_header, shim_files
    files = shim_files(set(HEADER) | {"PS104", "PS124", "PS222"})
    assert {"qnx_timerfd.h", "qnx_serial.h", "qnx_include/sys/errno.h"} <= set(files)
    code = (compat_header(set(HEADER)) + '#include "qnx_serial.h"\n#include <sys/errno.h>\n'
            "void delay(long ms);\n"           # the project's own delay(): renamed, no clash
            "int f(int fd){ int m = MAX(1, 2); char p[PATH_MAX]; (void)p;\n"
            " return qnx_serial_set_speed(fd, B921600) + qnx_serial_set_rtscts(fd, 1) + (int)CRTSCTS + m + EINTR; }\n")
    ok, diag = SDK.compile_snippet(code, flags=("-Wall", "-Wno-cpp", f"-I{SHIMS}", f"-I{SHIMS.parent}",
                                                f"-I{_forwarder(tmp_path, files)}"))
    assert ok, diag


def _forwarder(tmp_path, files):
    p = tmp_path / "qnx_include/sys/errno.h"
    p.parent.mkdir(parents=True)
    p.write_text(files["qnx_include/sys/errno.h"])
    return tmp_path / "qnx_include"


def test_eventfd_rule_writes_the_eventfd_shim():
    from shimyard.shims import link_snippets, shim_files
    files = shim_files({"PS103"})
    assert set(files) == {"qnx_include/sys/eventfd.h", "qnx_eventfd.c"}
    assert "int eventfd(unsigned int initval, int flags);" in files["qnx_include/sys/eventfd.h"]
    assert "-leventfd" not in link_snippets({"PS103", "PS604"})


@needs_sdk
@pytest.mark.parametrize("epoll_c", ["qnx_epoll_ionotify.c", "qnx_epoll.c"])
def test_eventfd_target_test_links_with_qcc(tmp_path, epoll_c):
    # data/shims/eventfd_test.c is the on-target check (tools/shim_checks_on_qnx.sh runs it)
    from shimyard.shims import shim_files
    inc = tmp_path / "inc/sys"
    inc.mkdir(parents=True)
    files = shim_files({"PS101", "PS103"})
    for name in ("epoll.h", "eventfd.h"):
        (inc / name).write_text(files[f"qnx_include/sys/{name}"])
    ok, diag = SDK.compile_snippet((SHIMS / "eventfd_test.c").read_text(), lang="c", link=True,
                                   flags=("-Wall", "-Wextra", "-Werror", f"-I{tmp_path / 'inc'}",
                                          str(SHIMS / "qnx_eventfd.c"), str(SHIMS / epoll_c),
                                          "-Wl,--wrap=read,--wrap=write,--wrap=close"))
    assert ok, diag


@needs_sdk
def test_bzero_compat_leaves_a_bzero_method_alone():
    # linyacool/WebServer's LogStream.h has FixedBuffer::bzero(); a bzero(p, n) macro broke it
    from shimyard.shims import compat_header
    code = (compat_header({"PS236"}) + "struct Buf { char d[8]; void bzero() { ::bzero(d, sizeof d); } };\n"
            "int f(void) { Buf b; b.bzero(); char x[4]; bzero(x, 4); return bcmp(x, b.d, 4) + !index(\"a:b\", ':'); }\n")
    ok, diag = SDK.compile_snippet(code, lang="c++", flags=("-Wall", "-Wextra", "-Werror"))
    assert ok, diag
