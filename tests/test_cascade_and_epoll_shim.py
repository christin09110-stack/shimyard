"""The knock-on (cascade) rule in verify_cascade."""
import pytest

from shimyard.verify_cascade import fold_cascades
from shimyard.verify_compile import Diag
from shimyard.verify_score import causes


def _tree(tmp_path):
    (tmp_path / "inc").mkdir()
    (tmp_path / "inc" / "smbus.h").write_text(
        "#include <linux/types.h>\nextern __s32 i2c_smbus_read_byte(int file);\n")
    (tmp_path / "tool.c").write_text('#include "inc/smbus.h"\nint main(void){return i2c_smbus_read_byte(0);}\n')
    return tmp_path


def test_implicit_call_folds_into_the_missing_header_of_its_declaring_header(tmp_path):
    root = _tree(tmp_path)
    items = [Diag("inc/smbus.h", 1, "error", "linux/types.h: No such file or directory", "linux/types.h",
                  "header", unit="tool.c"),
             Diag("inc/smbus.h", 2, "error", "unknown type name '__s32'", "__s32", unit="tool.c",
                  cascade_of="linux/types.h"),
             Diag("tool.c", 2, "error", "implicit declaration of function 'i2c_smbus_read_byte'",
                  "i2c_smbus_read_byte", unit="tool.c"),
             Diag("tool.c", 2, "error", "implicit declaration of function 'other_fn'", "other_fn", unit="tool.c")]
    assert fold_cascades(items, root) == 1
    assert items[2].folded_into == "linux/types.h" and items[3].folded_into == ""
    assert len(causes(items)) == 2          # linux/types.h (3 errors) + other_fn


def test_no_fold_across_units_or_when_header_compiled_clean(tmp_path):
    root = _tree(tmp_path)
    items = [Diag("inc/smbus.h", 1, "error", "linux/types.h: No such file or directory", "linux/types.h",
                  "header", unit="lib.c"),
             Diag("tool.c", 2, "error", "implicit declaration of function 'i2c_smbus_read_byte'",
                  "i2c_smbus_read_byte", unit="tool.c")]
    assert fold_cascades(items, root) == 0
    assert len(causes(items)) == 2


def test_fold_through_include_chain_when_error_was_kept_for_another_unit(tmp_path):
    root = _tree(tmp_path)
    items = [Diag("inc/smbus.h", 1, "error", "linux/types.h: No such file or directory", "linux/types.h",
                  "header", unit="lib.c", via=[("lib.c", 1), ("tool.c", 1)]),
             Diag("tool.c", 2, "error", "implicit declaration of function 'i2c_smbus_read_byte'",
                  "i2c_smbus_read_byte", unit="tool.c")]
    assert fold_cascades(items, root) == 1 and len(causes(items)) == 1


@pytest.mark.parametrize("backend", ["ionotify", "poll"])
def test_epoll_shim_is_generated_for_ps101_and_links_with_qcc(tmp_path, backend):
    from pathlib import Path

    from shimyard.sdk import find_sdk
    from shimyard.shims import link_snippets, shim_files
    files = shim_files({"PS101"}, epoll_backend=backend)
    assert set(files) == {"qnx_include/sys/epoll.h", "qnx_epoll.c"} and "-lepoll" not in link_snippets({"PS101"})
    sdk = find_sdk()
    if sdk is None:
        pytest.skip("QNX SDP 8.0 not installed")
    for name, text in files.items():
        (tmp_path / name).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / name).write_text(text)
    test = Path(__file__).resolve().parent.parent / "src/shimyard/data/shims/epoll_test.c"
    ok, diag = sdk.compile_snippet(test.read_text(), lang="c", link=True,
                                   flags=("-Wall", "-Wextra", "-Werror", f"-I{tmp_path / 'qnx_include'}",
                                          str(tmp_path / "qnx_epoll.c"), "-lsocket", "-Wl,--wrap=close"))
    assert ok, diag


def test_epoll_backend_defaults_to_ionotify_and_poll_stays_selectable(tmp_path, capsys):
    from shimyard.cli import main
    from shimyard.shims import shim_files
    default = shim_files({"PS101"})["qnx_epoll.c"]
    assert "ionotify(" in default and "MsgReceivePulse(" in default and "return \"ionotify\";" in default
    fallback = shim_files({"PS101"}, epoll_backend="poll")["qnx_epoll.c"]
    assert "ppoll(p" in fallback and "ionotify(" not in fallback
    with pytest.raises(ValueError):
        shim_files({"PS101"}, epoll_backend="select")
    src = tmp_path / "src"
    src.mkdir()
    (src / "loop.c").write_text("#include <sys/epoll.h>\nint main(void){ return epoll_create1(0); }\n")
    assert main(["shims", str(src), "-o", str(tmp_path / "gen"), "--epoll-backend", "poll"]) == 0
    assert "ppoll(p" in (tmp_path / "gen/qnx_epoll.c").read_text()
    assert "poll backend; compile once and link it with -Wl,--wrap=close" in capsys.readouterr().out
    assert main(["shims", str(src), "-o", str(tmp_path / "gen2")]) == 0
    assert "MsgReceivePulse(" in (tmp_path / "gen2/qnx_epoll.c").read_text()
    assert "ionotify backend" in capsys.readouterr().out


def _compat_tree(tmp_path):
    src = tmp_path / "src"
    src.mkdir()
    (src / "a.c").write_text("#include <pty.h>\n#include <limits.h>\n"
                             "int main(void){ int m; char p[PATH_MAX]; return forkpty(&m, p, 0, 0); }\n")
    return src


def test_shims_creates_a_missing_output_dir(tmp_path, capsys):
    # regression: `shims -o <new dir>` raised FileNotFoundError writing qnx_compat.h
    from shimyard.cli import main
    out = tmp_path / "does" / "not" / "exist"
    assert main(["shims", str(_compat_tree(tmp_path)), "-o", str(out)]) == 0
    hdr = (out / "qnx_compat.h").read_text()
    assert "PS212" in hdr and "#include <unix.h>" in hdr
    assert f"wrote {out / 'qnx_compat.h'}" in capsys.readouterr().out


def test_shims_unwritable_output_dir_is_a_clear_error_not_a_traceback(tmp_path, capsys):
    from shimyard.cli import main
    blocker = tmp_path / "a_file"
    blocker.write_text("")          # a regular file where a directory is needed: fails even as root
    assert main(["shims", str(_compat_tree(tmp_path)), "-o", str(blocker / "gen")]) == 2
    err = capsys.readouterr().err
    assert err.startswith("shimyard shims: cannot write ") and "qnx_compat.h" in err
    assert "Traceback" not in err


def test_shims_read_only_output_dir_is_a_clear_error(tmp_path, capsys):
    import os

    import pytest
    from shimyard.cli import main
    if os.geteuid() == 0:
        pytest.skip("root ignores directory permissions")
    ro = tmp_path / "ro"
    ro.mkdir()
    ro.chmod(0o500)
    try:
        assert main(["shims", str(_compat_tree(tmp_path)), "-o", str(ro)]) == 2
    finally:
        ro.chmod(0o700)
    assert "Permission denied" in capsys.readouterr().err


def test_epoll_shim_runs_its_target_test_on_the_host(tmp_path):
    """The generated epoll shim and epoll_test.c built with the host gcc (Linux) and run: the same
    checks as on QNX, including epoll_ctl() from another thread waking a wait with timeout -1."""
    import shutil
    import subprocess
    from pathlib import Path

    import pytest

    from shimyard.shims import shim_files
    cc = shutil.which("gcc") or shutil.which("cc")
    if cc is None:
        pytest.skip("no host C compiler")
    # the ionotify backend needs QNX's kernel; the poll() backend runs the same checks on Linux
    for name, text in shim_files({"PS101"}, epoll_backend="poll").items():
        (tmp_path / name).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / name).write_text(text)
    test = Path(__file__).resolve().parent.parent / "src/shimyard/data/shims/epoll_test.c"
    exe = tmp_path / "epoll_test"
    # glibc marks read/write warn_unused_result and knows recv is never weak-null; QNX's qcc build
    # keeps those warnings as errors (tools/shim_checks_on_qnx.sh)
    subprocess.run([cc, "-D_GNU_SOURCE", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-result",
                    "-Wno-address", f"-I{tmp_path / 'qnx_include'}", str(test), str(tmp_path / "qnx_epoll.c"),
                    "-lpthread", "-Wl,--wrap=close", "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    assert run.returncode == 0, run.stdout
    assert "PASS xthread: ADD from another thread wakes a wait with timeout -1" in run.stdout
    assert "PASS xthread: MOD re-arm from another thread" in run.stdout
    assert "ALL PASS" in run.stdout
