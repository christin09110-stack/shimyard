#!/usr/bin/env python3
"""Count the places where the mavlink-router QNX build stopped, and how many shimyard named first.

Reads only files already in results/port-demo-2:
  1-scan.txt          the scan, run before any build
  3-build-*.log       every QNX build attempt (configure + ninja), in order
  CHANGES.md          the 18 changes the port needed and where each came from

A "stop site" is a file:line where meson or the compiler reported an error. It counts as
"named first" when 1-scan.txt lists that same file and line.

Usage: python3 tools/build_stops.py [results/port-demo-2]
"""
import re
import sys
from pathlib import Path

d = Path(sys.argv[1] if len(sys.argv) > 1 else "results/port-demo-2")

flagged = set()
for line in (d / "1-scan.txt").read_text().splitlines():
    m = re.match(r"\s{4}(\S+)\s+line ([\d, ]+)", line)
    if m:
        for n in m.group(2).replace(" ", "").split(","):
            if n:
                flagged.add((m.group(1), int(n)))

err = re.compile(r"(?:mavlink-router|pristine)/((?:src/)?[\w./-]+):(\d+):(?:\d+:)? (?:fatal error|error|ERROR)")
logs = sorted(d.glob("3-build-*.log"))
sites = {}
for log in logs:
    for line in log.read_text(errors="replace").splitlines():
        m = err.search(line)
        if m:
            sites.setdefault((m.group(1), int(m.group(2))), log.name)

named = {s: s in flagged for s in sites}
rows = [r for r in (d / "CHANGES.md").read_text().splitlines() if re.match(r"\| \d+ \|", r)]
before = [r for r in rows if "| Finding" in r or "| Shim" in r]

out = [f"# build stops, from {d}/3-build-*.log against {d}/1-scan.txt", ""]
for log in logs:
    stopped = "build stopped" in log.read_text(errors="replace") or "ERROR:" in log.read_text(errors="replace")
    out.append(f"{log.name}: {'stopped' if stopped else 'completed'}")
out.append("")
out.append("stop sites (first log that hit each):")
for (f, n), log in sorted(sites.items(), key=lambda kv: kv[1]):
    out.append(f"  {f}:{n}  {'named by shimyard before the build' if named[(f, n)] else 'not named'}  ({log})")
out.append("")
out.append(f"stop sites named before the first build: {sum(named.values())} of {len(sites)}")
out.append(f"changes known before the first compile (CHANGES.md source = Finding or Shim): {len(before)} of {len(rows)}")
print("\n".join(out))

# port-demo-3 re-ran the port with the epoll shim that `shimyard shims` now generates (change 6).
later = d.parent / "port-demo-3" / "README.md"
if later.exists():
    m = re.search(r"so (\d+) of (\d+) changes come from findings or generated shims", later.read_text().replace("\n", " "))
    if m:
        print(f"with the generated epoll shim ({later}): {m.group(1)} of {m.group(2)}")
