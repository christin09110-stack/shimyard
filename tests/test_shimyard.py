import json
from pathlib import Path

from shimyard.cli import main
from shimyard.model import load_iosock, load_libref, load_rules
from shimyard.output import to_html, to_json, to_sarif, to_text
from shimyard.scanner import effort, scan

FIX = Path(__file__).parent / "fixtures" / "sample"
RULES = load_rules()


# Two oracles scraped from QNX's 8.0 docs: the C Library Reference index and the io-sock Socket API
# page (BSD socket calls live in libsocket and are documented there, not in the libref).
IOSOCK = load_iosock()


def test_catalogue_symbols_match_the_qnx_docs():
    lib = load_libref()
    for r in RULES:
        for s in r.missing_symbols:
            assert s not in lib, f"{r.id}: {s} is documented in the QNX 8.0 libref, so it is not missing"
            assert s not in IOSOCK, f"{r.id}: {s} is on the io-sock Socket API page, so it is not missing"
        for s in r.fix_symbols:
            assert s in lib or s in IOSOCK, f"{r.id}: suggested fix {s} is not in the QNX 8.0 docs"
        for k in ("calls", "symbols"):
            for s in (r.match or {}).get(k) or []:
                assert s not in IOSOCK, f"{r.id}: {s} is supported by io-sock"


def test_every_rule_has_fix_and_basis():
    for r in RULES:
        assert r.fix.strip() and r.message.strip()
        assert r.confidence in ("corpus", "doc", "skill", "sdk", "knowledge")
        if r.confidence == "corpus":
            assert r.evidence, f"{r.id}: corpus rule without evidence"


def _scan():
    return scan(FIX, RULES)


def test_finds_the_linuxisms():
    got = {(f.path, f.rule) for f in _scan().findings}
    for rule in ("PS101", "PS211", "PS401", "PS503", "PS504", "PS301"):
        assert ("linuxisms.c", rule) in got, rule
    assert ("CMakeLists.txt", "PS601") in got
    assert ("CMakeLists.txt", "PS610") in got


def test_skips_code_qnx_never_compiles_or_already_ported():
    res = _scan()
    assert not [f for f in res.findings if f.path == "ported.c"]
    # the prctl inside #ifdef __linux__ in linuxisms.c is not reported either
    assert not [f for f in res.findings if f.symbol == "prctl"]
    # nor the epoll_wait inside #ifdef __QNX__
    assert not [f for f in res.findings if f.symbol == "epoll_wait"]


def test_outputs_are_well_formed():
    res = _scan()
    eff = effort(res.findings, RULES)
    assert eff["points"] > 0
    j = json.loads(to_json(res, RULES, eff))
    assert len(j["findings"]) == len(res.findings)
    s = json.loads(to_sarif(res, RULES, eff))
    run = s["runs"][0]
    assert s["version"] == "2.1.0" and len(run["results"]) == len(res.findings)
    ids = [r["id"] for r in run["tool"]["driver"]["rules"]]
    assert all(ids[x["ruleIndex"]] == x["ruleId"] for x in run["results"])
    assert "porting points" in to_html(res, RULES, eff)
    assert "PS101" in to_text(res, RULES, eff)


def test_cli_fail_on(capsys):
    assert main(["scan", str(FIX), "--fail-on", "error"]) == 1
    assert main(["scan", str(FIX / ".." / ".." / "fixtures" / "sample"), "--fail-on", "never"]) == 0
    capsys.readouterr()
