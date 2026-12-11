"""shimyard command line.

  shimyard scan <dir> [--format text|json|sarif|html] [-o FILE] [--fail-on error|warning|never]
  shimyard shims <dir> [-o OUTDIR] [--epoll-backend ionotify|poll]
                                        write qnx_compat.h and shim sources + print link lines
  shimyard verify <dir> [-o JSON] [--html HTML] [--jobs N] [--configure-arg ARG ...]
                                        compile with qcc (QNX SDP 8.0) and check the scan against it
  shimyard rules [--format text|json]
"""
from __future__ import annotations

import argparse
import json
import sys

from .model import load_rules
from .output import to_html, to_json, to_sarif, to_text
from .scanner import effort, scan

FMT = {"text": to_text, "json": to_json, "sarif": to_sarif, "html": to_html}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="shimyard", description="Find Linux-only C/C++ before porting to QNX 8.0.")
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("scan", help="scan a source tree")
    s.add_argument("root")
    s.add_argument("--format", choices=sorted(FMT), default="text")
    s.add_argument("-o", "--output")
    s.add_argument("--rules", help="alternative rule catalogue (YAML)")
    s.add_argument("--fail-on", choices=["error", "warning", "never"], default="never",
                   help="exit 1 if a finding at or above this level exists (default never: always exit 0)")
    s.add_argument("--qnx-macros", action="store_true",
                   help="evaluate #if with the macros qcc really predefines (needs the QNX SDP 8.0)")
    s.add_argument("-D", dest="defines", action="append", default=[], metavar="NAME[=VALUE]",
                   help="a macro the project's QNX build defines (repeatable)")
    s.add_argument("--config-header", action="append", default=[],
                   help="a generated config.h from the QNX configure: its #define and /* #undef */ lines are used")
    s.add_argument("--source-url", help="HTML only: link template for findings, e.g. "
                   "https://github.com/OWNER/REPO/blob/main/{path}#L{line} (default: file:// links)")
    sh = sub.add_parser("shims", help="write qnx_compat.h and print link lines for a scanned tree")
    sh.add_argument("root")
    sh.add_argument("-o", "--outdir", default=".", help="where to write qnx_compat.h (default: .)")
    sh.add_argument("--epoll-backend", choices=("ionotify", "poll"), default="ionotify",
                    help="what the generated epoll waits on: ionotify() and pulses on a per-set channel, "
                         "cost independent of idle descriptors (default), or poll() over the whole set")
    v = sub.add_parser("verify", help="compile the project with qcc for QNX 8.0 and check the findings "
                       "against the compiler (needs the QNX SDP 8.0)")
    v.add_argument("root")
    v.add_argument("-o", "--output", help="write the full result as JSON")
    v.add_argument("--html", help="write an HTML report")
    v.add_argument("--jobs", type=int, default=8)
    v.add_argument("--configure-arg", action="append", default=[],
                   help="extra argument for the CMake/Meson configure step (repeatable), e.g. -DWITH_TLS=OFF")
    v.add_argument("--workdir", help="keep the QNX build directory and objects here")
    r = sub.add_parser("rules", help="list the rules")
    r.add_argument("--format", choices=["text", "json"], default="text")
    a = ap.parse_args(argv)

    rules = load_rules(getattr(a, "rules", None))
    if a.cmd == "rules":
        if a.format == "json":
            print(json.dumps([x.to_dict() for x in rules], indent=1))
        else:
            for x in rules:
                print(f"{x.id}  {x.severity:7s}  {x.title}  [{x.confidence}]")
        return 0

    if a.cmd == "verify":
        from .sdk import NO_SDK_MESSAGE, find_sdk
        from .verify import to_text, verify, write
        sdk = find_sdk()
        if sdk is None:
            sys.stderr.write(NO_SDK_MESSAGE)
            return 2
        doc = verify(a.root, sdk, rules, jobs=a.jobs, configure_args=[x for x in a.configure_arg],
                     workdir=a.workdir, progress=lambda m: sys.stderr.write(m + "\n"))
        text = to_text(doc)
        write(doc, a.output, a.html, rules)
        print(text)
        return 0

    cfg = None
    if a.cmd == "scan" and (a.qnx_macros or a.defines or a.config_header):
        from .config import build_config
        from .sdk import NO_SDK_MESSAGE, find_sdk
        sdk = find_sdk() if a.qnx_macros else None
        if a.qnx_macros and sdk is None:
            sys.stderr.write(NO_SDK_MESSAGE)
            return 2
        cfg = build_config(sdk, a.defines, a.config_header)
    res = scan(a.root, rules, config=cfg)
    if a.cmd == "shims":
        from pathlib import Path

        from .shims import compat_header, link_snippets, shim_files
        fired = {f.rule for f in res.findings if not f.feature_guarded}
        hdr = compat_header(fired)
        files = ({"qnx_compat.h": hdr} if hdr else {}) | shim_files(fired, epoll_backend=a.epoll_backend)
        for name, text in files.items():
            out = Path(a.outdir) / name
            try:
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_text(text)
            except OSError as e:
                sys.stderr.write(f"shimyard shims: cannot write {out}: {e.strerror or e}\n")
                return 2
            note = ("  (add -I for its directory)" if "/" in name else
                    "  (compile once and link it with -Wl,--wrap=read,--wrap=close: Linux expiry counts, plain close() frees timers)"
                    if name == "qnx_timerfd.c" else
                    "  (compile once and link it with -Wl,--wrap=read,--wrap=write,--wrap=close)"
                    if name == "qnx_eventfd.c" else
                    f"  ({a.epoll_backend} backend; compile once and link it with -Wl,--wrap=close)"
                    if name == "qnx_epoll.c" else "  (compile once and link it)" if name.endswith(".c") else "")
            print(f"wrote {out}{note}")
        print(link_snippets(fired) or "no extra QNX libraries needed")
        return 0
    eff = effort(res.findings, rules)
    if a.format == "html":
        text = to_html(res, rules, eff, source_url=a.source_url)
    else:
        text = FMT[a.format](res, rules, eff)
    if a.output:
        with open(a.output, "w") as fh:
            fh.write(text)
    else:
        sys.stdout.write(text + "\n")
    if a.fail_on != "never":
        lv = ["error"] if a.fail_on == "error" else ["error", "warning"]
        if any(f.severity in lv for f in res.findings):
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
