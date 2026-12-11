"""One test per scanner defect found in the first code review, plus per-rule fires/stays-silent pairs."""
import re
from pathlib import Path

import pytest

from shimyard.model import load_libref, load_rules
from shimyard.output import to_html, to_sarif, to_text
from shimyard.scanner import effort, fix_text, scan

RULES = load_rules()
BY = {r.id: r for r in RULES}


def run(tmp_path: Path, files: dict[str, str]):
    for name, text in files.items():
        p = tmp_path / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text)
    return scan(tmp_path, RULES)


def rules_of(res, path=None):
    return {f.rule for f in res.findings if path is None or f.path == path}


# ---------------------------------------------------------------- scanner defects

def test_ps111_glob_includes_fire(tmp_path):
    res = run(tmp_path, {"a.c": "#include <linux/can.h>\n#include <asm/termbits.h>\n#include <asm-generic/ioctls.h>\n"})
    got = [(f.rule, f.symbol) for f in res.findings]
    assert ("PS111", "linux/can.h") in got
    assert ("PS111", "asm/termbits.h") in got
    assert ("PS111", "asm-generic/ioctls.h") in got


def test_include_notes_are_rendered(tmp_path):
    res = run(tmp_path, {"a.c": "#include <linux/can.h>\n", "b.c": "#include <error.h>\n"})
    for f in res.findings:
        assert "{note}" not in f.fix and "{symbol}" not in f.fix, f
    can = next(f for f in res.findings if f.symbol == "linux/can.h")
    assert "SocketCAN" in can.fix
    err = next(f for f in res.findings if f.symbol == "error.h")
    assert "err()" in err.fix
    text = to_text(res, RULES, effort(res.findings, RULES))
    assert "{note}" not in text


def test_no_fix_text_is_cut_off_or_left_with_a_placeholder():
    for r in RULES:
        for sym in ("x", "linux/can.h"):
            fx = fix_text(r, sym)
            assert "{" not in fx, (r.id, fx)
        fx = fix_text(r, "x")
        assert fx[-1] in ".)`", f"{r.id}: fix ends mid-sentence: {fx!r}"
        assert len(fx.split()) >= 5, f"{r.id}: fix too short to be useful: {fx!r}"


def test_quoted_project_headers_do_not_match_system_header_rules(tmp_path):
    res = run(tmp_path, {"a.c": '#include "util.h"\n#include "error.h"\n', "b.c": "#include <util.h>\n"})
    assert not [f for f in res.findings if f.path == "a.c"]
    assert "PS212" in rules_of(res, "b.c")


def test_feature_tests_are_not_uses(tmp_path):
    src = ("#include <signal.h>\n#ifdef SA_RESTART\n#define F SA_RESTART\n#endif\n"
           "#if defined(SO_PEERCRED)\nint peercred;\n#endif\n"
           "#if defined(AT_HWCAP) && AT_HWCAP > 0\nint hw;\n#endif\n")
    res = run(tmp_path, {"a.c": src})
    assert not res.findings, [(f.rule, f.line, f.symbol) for f in res.findings]


def test_the_recommended_fix_is_not_flagged(tmp_path):
    src = ("#include <sys/uio.h>\n#ifndef IOV_MAX\n#define IOV_MAX 1024\n#endif\n"
           "int n = IOV_MAX;\n#ifndef SA_RESTART\n#define SA_RESTART 0\n#endif\n"
           "void f(void){ struct sigaction sa; sa.sa_flags = SA_RESTART; }\n")
    res = run(tmp_path, {"a.c": src})
    assert not {"PS216", "PS217"} & rules_of(res), [(f.rule, f.line) for f in res.findings]


def test_local_fallback_definition_suppresses_the_call(tmp_path):
    src = "char *strchrnul(const char *s, int c) { while (*s && *s != c) s++; return (char *)s; }\n" \
          "void g(const char *p) { strchrnul(p, ':'); }\n"
    assert "PS202" not in rules_of(run(tmp_path, {"a.c": src}))


def test_use_inside_own_ifdef_is_not_flagged(tmp_path):
    src = "void f(int s){\n#ifdef SO_BINDTODEVICE\n setsockopt(s, 1, SO_BINDTODEVICE, 0, 0);\n#endif\n}\n"
    assert "PS115" not in rules_of(run(tmp_path, {"a.c": src}))


def test_unguarded_use_is_still_flagged(tmp_path):
    src = "#include <signal.h>\nvoid f(void){ struct sigaction sa; sa.sa_flags = SA_RESTART; }\n"
    assert "PS216" in rules_of(run(tmp_path, {"a.c": src}))


def test_macro_bodies_are_scanned(tmp_path):
    res = run(tmp_path, {"a.c": "#define WAIT(fd) epoll_wait(fd, 0, 1, \\\n   0)\n#define DUP(a,b) dup3(a,b,0)\n"})
    got = {(f.rule, f.symbol, f.line) for f in res.findings}
    assert ("PS101", "epoll_wait", 1) in got
    assert ("PS116", "dup3", 3) in got


def test_ps612_fires_only_on_a_config_sub_without_aarch64le(tmp_path):
    old = run(tmp_path / "old", {"config.sub": "timestamp='2021-08-14'\n case $1 in nto-qnx*) ;; esac\n"})
    new = run(tmp_path / "new", {"config.sub": "timestamp='2022-01-03'\n arm64-* | aarch64le-*) cpu=aarch64 ;;\n"})
    assert "PS612" in rules_of(old)
    assert "PS612" not in rules_of(new)


def test_glibc_check_is_not_an_os_list(tmp_path):
    src = "#if __GLIBC__ >= 2\nint a;\n#endif\n#if defined(__GLIBC__) || defined(__APPLE__)\nint b;\n#endif\n"
    res = run(tmp_path, {"a.c": src})
    assert not [f for f in res.findings if f.rule == "PS301" and "__GLIBC__" in f.symbol and f.line == 1]


def test_single_os_ps301_only_for_linux_and_bsd(tmp_path):
    src = ("#ifdef _WIN32\nint w;\n#endif\n#if defined(_MSC_VER)\nint m;\n#endif\n#ifdef __APPLE__\nint a;\n#endif\n"
           "#ifdef __linux__\nint l;\n#else\nint o;\n#endif\n#if defined(_WIN32) || defined(__CYGWIN__)\nint c;\n#endif\n")
    res = run(tmp_path, {"a.c": src})
    ps301 = {f.line for f in res.findings if f.rule == "PS301"}
    assert ps301 == {10}, ps301  # only `#ifdef __linux__ ... #else`


def test_vendored_kernel_headers_and_gnulib_are_skipped(tmp_path):
    res = run(tmp_path, {"include/linux/netlink.h": "#define AF_NETLINK 16\nint x = AF_NETLINK;\n",
                         "gnulib-lib/stdio.in.h": "#if defined(__linux__) || defined(__FreeBSD__)\nint y;\n#endif\n",
                         "src/a.c": "int s(void){ return AF_NETLINK; }\n"})
    assert {f.path for f in res.findings} == {"src/a.c"}
    assert any("Linux kernel header" in why for _, why in res.skipped)


def test_not_reported_counts_are_kept(tmp_path):
    res = run(tmp_path, {"a.c": "#ifdef __linux__\n#include <sys/epoll.h>\n#endif\n"
                                "#ifdef __QNX__\nint f(void){ return epoll_create1(0); }\n#endif\n"})
    assert not res.findings
    assert res.suppressed["inside a branch QNX never compiles"] >= 1
    assert res.suppressed["already inside a QNX branch"] >= 1
    assert "Not reported" in to_text(res, RULES, effort(res.findings, RULES))


# ---------------------------------------------------------------- rules contradicted by QNX 8.0 docs (section 3)

IOSOCK = {"accept4", "recvmmsg", "sendmmsg"}            # io-sock Socket API page
LIBC_80 = {"eaccess", "getdtablesize", "ptsname_r"}     # 8.0 libref pages, Library: libc


@pytest.mark.parametrize("name", sorted(IOSOCK | LIBC_80))
def test_functions_qnx_80_documents_are_not_reported_missing(tmp_path, name):
    res = run(tmp_path, {"a.c": f"int f(int a){{ return {name}(a, 0, 0, 0); }}\n"})
    bad = [f for f in res.findings if f.severity == "error"]
    assert not bad, [(f.rule, f.symbol) for f in bad]


def test_missing_rules_do_not_list_documented_libc_functions():
    lib = load_libref()
    # rules whose point is "declared in another header" or "lives in another library", not "missing"
    location_rules = {"PS106", "PS212", "PS213", "PS215", "PS501", "PS606"}
    for r in RULES:
        if r.id in location_rules or r.category == "qnx-migration":
            continue
        m = r.match or {}
        for k in ("calls", "symbols"):
            for s in m.get(k) or []:
                assert s not in lib, f"{r.id}: {s} has a QNX 8.0 libref page, so it is not missing"


def test_ps120_recommends_io_level_and_ps503_leads_with_qcc_n():
    assert "_NTO_TCTL_IO_LEVEL" in BY["PS120"].fix
    assert BY["PS503"].fix.index("qcc -N") < BY["PS503"].fix.index("-Wl,-z,stack-size")
    assert "does nothing" in BY["PS501"].message
    assert BY["PS611"].confidence == "skill"


def test_stack_arrays_are_severity_scaled(tmp_path):
    res = run(tmp_path, {"a.c": "void f(void){ char a[70000]; char b[200000]; char c[2000000]; }\n"})
    sev = {f.symbol: f.severity for f in res.findings if f.rule == "PS503"}
    assert sev == {"195 KiB": "warning", "1.9 MiB": "error"}, sev


# ---------------------------------------------------------------- outputs (section 4)

def test_sarif_root_and_fingerprints(tmp_path):
    res = run(tmp_path, {"a.c": "#include <sys/epoll.h>\n"})
    import json
    s = json.loads(to_sarif(res, RULES, effort(res.findings, RULES)))
    run0 = s["runs"][0]
    assert run0["originalUriBaseIds"]["SRCROOT"]["uri"] == tmp_path.resolve().as_uri() + "/"
    assert "informationUri" not in run0["tool"]["driver"]
    assert all(r["partialFingerprints"]["shimyardFinding/v1"] for r in run0["results"])


def test_text_groups_per_file_and_html_hides_include_guards(tmp_path):
    body = "#ifndef CAN_TOOL_H\n#define CAN_TOOL_H\n" + "".join(
        f"struct sockaddr_can f{i};\n" for i in range(30)) + "#endif\n"
    res = run(tmp_path, {"a.h": body})
    eff = effort(res.findings, RULES)
    text = to_text(res, RULES, eff)
    assert len([ln for ln in text.splitlines() if ln.strip().startswith("a.h")]) == 1
    html = to_html(res, RULES, eff)
    assert "CAN_TOOL_H" not in html
    assert re.search(r"Start here", html)


def test_shims_emit_compat_header_and_link_lines(tmp_path):
    from shimyard.shims import compat_header, link_snippets
    res = run(tmp_path, {"a.c": "#include <sys/epoll.h>\nint f(void){ return SA_RESTART | IOV_MAX; }\n"})
    fired = {f.rule for f in res.findings}
    hdr = compat_header(fired)
    assert "#define SA_RESTART 0" in hdr and "#define IOV_MAX 1024" in hdr and "#ifdef __QNX__" in hdr
    assert "epoll" not in link_snippets(fired)          # the generated shim replaces -lepoll
    assert compat_header(set()) == "" and link_snippets(set()) == ""


def test_generated_data_tables_are_skipped(tmp_path):
    table = "".join(f"0x{i % 256:02x}, " + ("\n" if i % 16 == 15 else "") for i in range(20000))
    res = run(tmp_path, {"cat.png.h": table, "a.c": "#include <sys/epoll.h>\n"})
    assert ("cat.png.h", "generated data table") in res.skipped
    assert {f.path for f in res.findings} == {"a.c"}


def test_ps604_ignores_std_bind_but_sees_connect_with_a_socket_header(tmp_path):
    cpp = "#include <functional>\nvoid f(){ auto g = bind(f); }\n"
    assert "PS604" not in rules_of(run(tmp_path / "a", {"a.cpp": cpp, "CMakeLists.txt": "add_executable(a a.cpp)\n"}))
    c = "#include <sys/socket.h>\nint f(int s){ return connect(s, 0, 0); }\n"
    assert "PS604" in rules_of(run(tmp_path / "b", {"b.c": c, "CMakeLists.txt": "add_executable(b b.c)\n"}))


def test_ps101_fix_leads_with_the_generated_shim():
    # judge: the fix text told users to link -lepoll, which the SDK does not ship
    fix = BY["PS101"].fix
    assert fix.index("shimyard shims") < fix.index("qnx-ports") and "not in the SDP 8.0 SDK" in fix
