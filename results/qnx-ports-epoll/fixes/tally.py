"""tally.py <checks log>: pass/fail/never-ran over the 81 checks, crashed groups counted from the run they died in."""
import re, sys
runs, cur = [], None
for line in open(sys.argv[1], errors="replace"):
    if line.startswith("== run "): cur = []; runs.append(cur)
    elif cur is not None: cur.append(line.rstrip("\n"))
died = [l[5:] for r in runs for l in r if l.startswith("DIED ")]
p = f = 0
final = runs[-1]
p += sum(l.startswith("PASS") for l in final); f += sum(bool(re.match(r"FAIL [^:]", l)) for l in final)
for r in runs[:-1]:
    g = [l for l in r if l.startswith("DIED ")][0][5:]
    seg = False
    for l in r:
        if l.endswith("[group] " + g): seg = True
        elif "[group]" in l: seg = False
        elif seg and l.startswith("PASS"): p += 1
        elif seg and re.match(r"FAIL [^:]", l): f += 1
print(f"pass {p}, fail {f}, never ran {81 - p - f}, crashed groups: {', '.join(died) or 'none'}")
