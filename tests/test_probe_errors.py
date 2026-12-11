"""The SDK audit must not read a qcc failure without a diagnostic as "absent" (a flaky audit run)."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from sdk_probe import Probe, ProbeError  # noqa: E402


class FakeSdk:
    """compile_snippet answers from a script: each call pops the next (ok, diag)."""
    include = Path("/nonexistent")

    def __init__(self, answers):
        self.answers = list(answers)

    def compile_snippet(self, code, **kw):
        return self.answers.pop(0)


def test_real_missing_header_is_absent():
    p = Probe(FakeSdk([(False, "probe.c:1:10: fatal error: sys/epoll.h: No such file or directory")]))
    assert p.header("sys/epoll.h")["status"] == "absent" and not p.probe_failures


def test_silent_failure_is_retried_then_answers():
    p = Probe(FakeSdk([(False, ""), (True, "")]))
    assert p.header("unistd.h")["status"] == "present"
    assert len(p.probe_failures) == 1


def test_silent_failure_twice_raises():
    p = Probe(FakeSdk([(False, "Killed"), (False, "cc: cannot fork")]))
    with pytest.raises(ProbeError):
        p.header("unistd.h")


def test_timeout_raises():
    class Slow(FakeSdk):
        def compile_snippet(self, code, **kw):
            raise TimeoutError("qcc took too long")
    with pytest.raises(ProbeError):
        Probe(Slow([])).snippet("int x;\n")


@pytest.mark.parametrize("diag", [
    "/q/usr/include/stdlib.h:44:1: error: unknown type name 'inline'",
    "cc1: error: '-fsplit-stack' is not supported by this compiler configuration",
    "probe.o: in function `main': probe.c:(.text+0x5): undefined reference to `socket'",
])
def test_compiler_reasons_count_as_answers(diag):
    assert Probe(FakeSdk([(False, diag)])).snippet("int x;\n")["compiles"] is False
