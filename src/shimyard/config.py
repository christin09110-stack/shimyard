"""Macro configuration for a configured scan: what the QNX build really defines.

Sources, in the order they are applied:
  qcc -dM -E       the toolchain's predefined macros (__QNX__, __QNXNTO__, __x86_64__ ...)
  -D flags         the project's command-line defines (shimyard scan -D, or a unit's flags)
  config header    a generated config.h: `#define HAVE_X 1` is defined, `/* #undef HAVE_X */`
                   is known to be undefined
verify goes further and uses each unit's full `qcc -dM -E` output (ppeval.Config.complete).
"""
from __future__ import annotations

import re
import subprocess
from pathlib import Path

from .ppeval import Config
from .sdk import TARGETS, VERIFY_ARCH

_DM = re.compile(r"^#define\s+([A-Za-z_]\w*)(?:\(.*?\))?(?:\s+(.*))?$")
_UNDEF = re.compile(r"^\s*/\*\s*#\s*undef\s+([A-Za-z_]\w*)\s*\*/")


def parse_dm(text: str) -> dict[str, str]:
    out = {}
    for ln in text.splitlines():
        m = _DM.match(ln.strip())
        if m:
            out[m.group(1)] = (m.group(2) or "").strip()
    return out


def qnx_predefined(sdk, lang: str = "c") -> dict[str, str]:
    variant = TARGETS[VERIFY_ARCH] + ("_cxx" if lang == "c++" else "")
    r = subprocess.run([sdk.qcc, f"-V{variant}", "-dM", "-E", "-x", "c++" if lang == "c++" else "c", "-"],
                       input="", capture_output=True, text=True, env=sdk.env, timeout=60)
    return parse_dm(r.stdout) if r.returncode == 0 else {}


def parse_defines(flags: list[str]) -> dict[str, str]:
    out = {}
    for f in flags:
        if f.startswith("-D") and len(f) > 2:
            name, _, val = f[2:].partition("=")
            out[name] = val if _ else "1"
    return out


def parse_config_header(path: str | Path) -> tuple[dict[str, str], set[str]]:
    defined, undefined = {}, set()
    for ln in Path(path).read_text(errors="replace").splitlines():
        m = _DM.match(ln.strip())
        if m:
            defined[m.group(1)] = (m.group(2) or "").strip()
            continue
        u = _UNDEF.match(ln)
        if u:
            undefined.add(u.group(1))
    return defined, undefined


def build_config(sdk=None, defines: list[str] | None = None, headers: list[str] | None = None) -> Config | None:
    """Config for `shimyard scan --qnx-macros/-D/--config-header`; None when nothing was given."""
    if sdk is None and not defines and not headers:
        return None
    cfg = Config()
    if sdk is not None:
        cfg.defined.update(qnx_predefined(sdk))
    cfg.defined.update(parse_defines([d if d.startswith("-D") else "-D" + d for d in defines or []]))
    for h in headers or []:
        d, u = parse_config_header(h)
        cfg.defined.update(d)
        cfg.undefined |= u - set(d)
    return cfg
