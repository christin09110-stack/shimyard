from __future__ import annotations

from dataclasses import asdict, dataclass, field
from importlib import resources
from pathlib import Path

import yaml

SEVERITIES = ("error", "warning", "note")
CATEGORIES = {
    "linux-kernel-api": "Linux kernel interfaces",
    "glibc": "glibc and GNU extensions",
    "libc-difference": "QNX libc differences",
    "platform-guard": "Platform conditionals",
    "filesystem-layout": "/proc, /sys and device paths",
    "rt-readiness": "Real-time readiness",
    "build-system": "Build system",
    "qnx-migration": "QNX 7 to QNX 8.0 migration",
}


@dataclass
class Rule:
    id: str
    name: str
    title: str
    category: str
    severity: str
    message: str
    fix: str
    effort_setup: float = 1.0
    effort_per_file: float = 0.5
    match: dict = field(default_factory=dict)
    include_notes: dict = field(default_factory=dict)
    docs: list = field(default_factory=list)
    evidence: list = field(default_factory=list)
    confidence: str = "corpus"
    fix_symbols: list = field(default_factory=list)
    missing_symbols: list = field(default_factory=list)
    fix_tokens: list = field(default_factory=list)   # what a hunk applying this rule's fix adds (eval only)
    # SDK audit (tools/sdk_audit.py): matched names the rule knows the SDP 8.0 install still has,
    # and fix names that come from an optional package or a qnx-ports library, not the base SDP
    sdk_present: list = field(default_factory=list)
    sdk_optional: list = field(default_factory=list)
    # build-setting rules (strict -std, C90): verify confirms them by any QNX-only compile error whose
    # message matches this regex, anywhere in the project (the setting applies to every unit)
    verify_errors: str = ""
    # a build-setting rule whose fix is a define: verify recompiles each failing unit with -D<this>
    # and credits the rule with exactly the errors that disappear (verify_probe)
    verify_define: str = ""
    runtime: bool = False    # the claim is about run time; code compiles, so verify cannot judge it

    def to_dict(self) -> dict:
        return asdict(self)


@dataclass
class Finding:
    rule: str
    severity: str
    path: str              # relative to scan root, forward slashes
    line: int
    column: int
    end_line: int
    snippet: str
    message: str
    symbol: str = ""
    guard: list = field(default_factory=list)
    feature_guarded: bool = False
    confidence: str = "corpus"
    fix: str = ""          # the rule's fix with per-symbol advice filled in

    def key(self) -> tuple:
        return (self.path, self.line, self.rule, self.symbol)

    def to_dict(self) -> dict:
        return asdict(self)


def _rule_from(d: dict) -> Rule:
    eff = d.pop("effort", {}) or {}
    r = Rule(effort_setup=float(eff.get("setup", 1.0)),
             effort_per_file=float(eff.get("per_file", 0.5)), **d)
    if r.severity not in SEVERITIES:
        raise ValueError(f"{r.id}: bad severity {r.severity}")
    if r.category not in CATEGORIES:
        raise ValueError(f"{r.id}: bad category {r.category}")
    return r


def load_rules(path: str | Path | None = None) -> list[Rule]:
    if path is None:
        text = resources.files("shimyard").joinpath("rules/catalogue.yaml").read_text()
    else:
        text = Path(path).read_text()
    raw = yaml.safe_load(text)
    rules = [_rule_from(dict(d)) for d in raw["rules"]]
    ids = [r.id for r in rules]
    dup = {i for i in ids if ids.count(i) > 1}
    if dup:
        raise ValueError(f"duplicate rule ids: {sorted(dup)}")
    return rules


def load_iosock() -> dict[str, str]:
    """Functions the QNX 8.0 io-sock Socket API page lists (libsocket) -> doc URL."""
    return load_libref("data/qnx80_iosock.tsv")


def load_libref(name: str = "data/qnx80_libref.tsv") -> dict[str, str]:
    """Names documented in the QNX 8.0 C Library Reference -> doc URL."""
    out: dict[str, str] = {}
    text = resources.files("shimyard").joinpath(name).read_text()
    for line in text.splitlines():
        if not line or line.startswith("#"):
            continue
        name, _, url = line.partition("\t")
        out[name] = url
    return out
