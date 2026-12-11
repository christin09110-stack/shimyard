"""Fixes from verify set 1 (now development data): include reach through project and QNX
headers, fallback definitions QNX never compiles, -lsocket detection, strict-ISO and baud rules,
project-wide confirmation, qcc -ansi, driver-only failures, automake SUBDIRS."""
from pathlib import Path

from shimyard.matchers import links_library
from shimyard.model import load_rules
from shimyard.ppeval import Config
from shimyard.reach import with_qnx_closure
from shimyard.scanner import scan
from shimyard.verify_autotools import built_dirs, compile_entries
from shimyard.verify_compile import Diag, driver_errors, qcc_flag
from shimyard.verify_score import judge

RULES = load_rules()
BY = {r.id: r for r in RULES}


def _rules(tmp_path, files: dict, **kw) -> set:
    d = tmp_path / "p"
    d.mkdir(parents=True)
    for name, text in files.items():
        (d / name).parent.mkdir(parents=True, exist_ok=True)
        (d / name).write_text(text + "\n")
    return {(f.rule, f.path) for f in scan(d, RULES, **kw).findings}


def test_qnx_closure_is_measured():
    got = with_qnx_closure({"sys/socket.h"})
    assert {"sys/select.h", "sys/time.h"} <= got and "unix.h" not in got


def test_select_through_project_header_or_socket_h_is_not_flagged(tmp_path):
    use = "int f(void){ fd_set s; FD_ZERO(&s); return select(0, &s, 0, 0, 0); }"
    assert ("PS210", "a.c") in _rules(tmp_path / "1", {"a.c": "#include <stdio.h>\n" + use})
    assert ("PS210", "a.c") not in _rules(tmp_path / "2", {"a.c": "#include <sys/socket.h>\n" + use})
    assert ("PS210", "src/a.c") not in _rules(tmp_path / "3", {
        "src/a.c": '#include "common.h"\n' + use, "src/common.h": "#include <sys/time.h>"})


def test_fallback_definition_qnx_never_compiles_is_not_local(tmp_path):
    src = ("#include <stdio.h>\nint go(void){ return forkpty(0, 0, 0, 0); }\n"
           "#ifndef HAVE_FORKPTY\nint forkpty(int *a, char *n, void *t, void *w){ return -1; }\n#endif")
    assert ("PS212", "m.c") not in _rules(tmp_path / "1", {"m.c": src})   # HAVE_FORKPTY unknown: local
    cfg = Config(defined={"HAVE_FORKPTY": "1"}, complete=True)
    found = _rules(tmp_path / "2", {"m.c": src}, file_configs={"m.c": cfg})
    assert ("PS212", "m.c") in found


def test_os_switch_header_under_include_linux_is_scanned(tmp_path):
    sw = '#ifdef __linux__\n#include "linux/input.h"\n#elif __FreeBSD__\n#include "freebsd/input.h"\n#endif'
    found = _rules(tmp_path, {"include/linux/input.h": sw, "include/linux/uinput.h": "#include <linux/types.h>"})
    assert any(p == "include/linux/input.h" for _, p in found)
    assert not any(p == "include/linux/uinput.h" for _, p in found)


def test_links_library_needs_a_link_context():
    assert links_library("AC_SEARCH_LIBS([getaddrinfo], [socket])", "socket")
    assert links_library("target_link_libraries(app PRIVATE socket)", "socket")
    assert links_library("LIBS += -lsocket", "socket")
    assert not links_library("AC_CHECK_FUNCS([dup2 select socket strchr])", "socket")
    assert not links_library("AC_CHECK_HEADERS([sys/socket.h])", "socket")


def test_microcom_shape_flags_libsocket(tmp_path):
    found = _rules(tmp_path, {"configure.ac": "AC_CHECK_FUNCS([socket])",
                              "t.c": "#include <sys/socket.h>\nint f(void){ return socket(0,0,0); }"})
    assert ("PS604", "t.c") in found


def test_strict_iso_and_baud_rules(tmp_path):
    found = _rules(tmp_path, {"CMakeLists.txt": "set(CMAKE_C_EXTENSIONS OFF)\nadd_definitions(-std=c99)",
                              "meson.build": "project('x', 'c', default_options : ['c_std=gnu99'])",
                              "s.c": "#include <termios.h>\nint b(void){ return B230400; }"})
    assert ("PS227", "CMakeLists.txt") in found and ("PS227", "meson.build") not in found
    assert ("PS228", "s.c") in found
    assert BY["PS208"].severity == "note"   # qcc only warns "min redefined"


def test_project_wide_confirmation():
    # PS227 is credited only with errors -D_QNX_SOURCE was seen to clear, not every implicit declaration
    items = [Diag("x.c", 4, "error", "implicit declaration of function 'strdup' [-Werror=implicit-function-declaration]",
                  "strdup", "compile", cleared=True),
             Diag("y.c", 9, "error", "implicit declaration of function 'epoll_create1' [-Werror=implicit-function-declaration]",
                  "epoll_create1", "compile")]
    fs = [{"rule": "PS227", "path": "CMakeLists.txt", "line": 66, "symbol": "CMAKE_C_EXTENSIONS OFF",
           "severity": "warning", "feature_guarded": False},
          {"rule": "PS603", "path": "configure.ac", "line": 9, "symbol": "-ansi", "severity": "error",
           "feature_guarded": False}]
    judge(fs, items, BY, compiled={"x.c"}, linked=set())
    assert [f["status"] for f in fs] == ["confirmed", "not confirmed"] and items[0].found_by == ["PS227"]
    assert items[1].found_by == [] and items[0].credit == {"PS227": "setting"}


def test_qcc_flag_spelling_and_driver_errors(tmp_path):
    assert qcc_flag("-ansi", "c") == "-std=c90" and qcc_flag("--std=c89", "c") == "-std=c89"
    assert qcc_flag("-ansi", "c++") == "-std=c++98" and qcc_flag("-O2", "c") == "-O2"
    unit = type("U", (), {"source": tmp_path / "a.c", "cwd": tmp_path})()
    (d,) = driver_errors("cc: -ansi no longer supported\n", unit, tmp_path)
    assert d.path == "a.c" and d.kind == "driver" and "-ansi no longer supported" in d.message


def test_errors_outside_the_project_are_not_driver_errors(tmp_path):
    """lldpd (set 2): an error in a header outside the tree, then `compilation terminated due to
    -Wfatal-errors`, was recorded as a driver error; only a run with no diagnostic at all is one."""
    from shimyard.verify_compile import _compile
    import shutil
    if not shutil.which("gcc"):
        return
    (tmp_path / "inc").mkdir()
    (tmp_path / "inc" / "x.h").write_text("int broken(\n")
    (tmp_path / "p").mkdir()
    (tmp_path / "p" / "a.c").write_text("#include <x.h>\nint a;\n")
    unit = type("U", (), {"source": tmp_path / "p" / "a.c", "cwd": tmp_path / "p", "lang": "c",
                          "flags": [f"-I{tmp_path / 'inc'}", "-Wfatal-errors"]})()
    ok, errs, _ = _compile(["gcc"], "-idirafter{}", unit, tmp_path / "p", {}, ["-fsyntax-only"])
    assert not ok and all(e.kind != "driver" for e in errs)


def test_compile_entries_split_depbase_semicolon():
    out = ("make: Entering directory '/b/src'\n"
           "depbase=`echo x.o | sed 's|[^/]*$|.deps/&|;s|\\.o$||'`;\\\n"
           "/sdk/x86_64-pc-nto-qnx8.0.0-gcc -DHAVE_CONFIG_H -I. -c -o x.o x.c\n"
           "make: Leaving directory '/b/src'\n")
    (e,) = compile_entries(out, {"x86_64-pc-nto-qnx8.0.0-gcc"})
    assert e["arguments"][0] == "/sdk/x86_64-pc-nto-qnx8.0.0-gcc" and e["file"] == "x.c"


def test_built_dirs_follow_evaluated_subdirs(tmp_path):
    (tmp_path / "Makefile").write_text("SUBDIRS = lib\n")
    for d, sub in (("lib", ""), ("tests", ""), ("examples", "")):
        (tmp_path / d).mkdir()
        (tmp_path / d / "Makefile").write_text(f"SUBDIRS = {sub}\n")
    import subprocess

    def run(cmd, env, log, cwd=None, keep_log=True):
        return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True).stdout
    got = [Path(p).name for p in built_dirs(tmp_path, {}, run)]
    assert got == [tmp_path.resolve().name, "lib"]


def test_ppeval_config_is_scoped_to_the_block():
    # judge: module-global config; now a ContextVar set only inside using_config()
    from shimyard.ppeval import Config, macro_truth, using_config
    assert macro_truth("HAVE_FOO_BAR") is None
    with using_config(Config(defined={"HAVE_FOO_BAR": "1"}, complete=True)):
        assert macro_truth("HAVE_FOO_BAR") is True and macro_truth("HAVE_OTHER") is False
    assert macro_truth("HAVE_FOO_BAR") is None and macro_truth("HAVE_OTHER") is None
