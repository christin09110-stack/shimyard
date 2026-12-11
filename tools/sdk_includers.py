"""Which QNX 8.0 system headers pull in a given header, measured with qcc (not read from the text).

    python tools/sdk_includers.py [~/qnx800] > src/shimyard/data/qnx80_includers.json

For each public header (usr/include/*.h, sys/, net/, netinet/, arpa/) run `qcc -E -Wp,-M` on a file that
includes only it, in qcc's default C mode, and record which of the TARGETS end up included. The
scanner uses this for "X used without <hdr>" rules: on QNX `<sys/socket.h>` already includes
`<sys/select.h>` and `<sys/time.h>`, so a file that includes it is not missing them.
"""
import json
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

TARGETS = ["sys/select.h", "sys/time.h", "unix.h", "limits.h", "sys/param.h", "strings.h", "stdarg.h",
           "sys/memstream.h", "sys/types.h", "time.h"]
DIRS = ["", "sys", "net", "netinet", "arpa"]


def closure(qcc, env, inc: Path, hdr: str) -> set[str]:
    r = subprocess.run([qcc, "-Vgcc_ntox86_64", "-E", "-Wp,-M", "-x", "c", "-"], input=f"#include <{hdr}>\n",
                       capture_output=True, text=True, env=env, timeout=60)
    if r.returncode != 0:
        return set()
    out = set()
    for tok in r.stdout.replace("\\\n", " ").split():
        p = Path(tok)
        try:
            out.add(p.resolve().relative_to(inc.resolve()).as_posix())
        except ValueError:
            pass
    return out


def main(base: str) -> None:
    base = Path(os.path.expanduser(base))
    inc = base / "target/qnx/usr/include"
    host = base / "host/linux/x86_64"
    env = {**os.environ, "QNX_HOST": str(host), "QNX_TARGET": str(base / "target/qnx"),
           "PATH": f"{host}/usr/bin:" + os.environ["PATH"]}
    qcc = str(host / "usr/bin/qcc")
    hdrs = sorted(p.relative_to(inc).as_posix() for d in DIRS for p in (inc / d).glob("*.h"))
    with ThreadPoolExecutor(8) as ex:
        res = dict(zip(hdrs, ex.map(lambda h: closure(qcc, env, inc, h), hdrs)))
    out = {t: sorted(h for h, c in res.items() if t in c and h != t) for t in TARGETS}
    json.dump({"sdk": "QNX SDP 8.0, qcc -Vgcc_ntox86_64 -E -Wp,-M, default C mode", "headers_probed": len(hdrs),
               "includers": out}, sys.stdout, indent=0)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "~/qnx800")
