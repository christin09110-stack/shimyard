"""Summarise an LTP syscalls run under shimx.
usage: python3 summarize.py results.txt[,results2.txt...] syscalls.list [logs_dir[,logs_dir2...]] [--causes]
Later results files override earlier ones (use for re-runs of a subset).
Exit status of an LTP test: 0 pass; bit 1 TFAIL, 2 TBROK, 4 TWARN, 32 TCONF (skipped: feature
missing). 124/137 from the runner's timeout, or LTP's own "Test timeouted": TIMEOUT; other >128:
killed by a signal (CRASH)."""
import collections, os, re, sys

args = [a for a in sys.argv[1:] if not a.startswith('--')]
causes = '--causes' in sys.argv
res = {}
for f in args[0].split(','):
    for line in open(f):
        p = line.split()
        if len(p) == 3: res[p[0]] = (int(p[1]), int(p[2]))
names = [l.split()[0] for l in open(args[1]) if l.strip() and not l.startswith('#')]
logdirs = args[2].split(',') if len(args) > 2 else []

def log(name):
    for d in reversed(logdirs):        # later dirs (re-runs) win
        p = os.path.join(d, name + '.log')
        if os.path.exists(p):
            return open(p, errors='replace').read()
    return ''

def verdict(rc, text):
    if rc in (124, 137) or 'Test timeouted' in text or 'Test timed out' in text: return "TIMEOUT"
    if rc == 0: return "PASS"
    if rc == 32: return "CONF"
    if rc == 127 or rc == 126: return "NOTRUN"
    if rc >= 128: return "CRASH"
    if rc & 2: return "BROK"
    if rc & 1: return "FAIL"
    if rc & 32: return "CONF"
    if rc == 4: return "PASS"      # warnings only
    return "FAIL"

def area(name):
    n = re.sub(r'(_16|_64)$', '', name)
    n = re.sub(r'_?\d+$', '', n)
    return n

def norm(msg):
    msg = re.sub(r'0x[0-9a-f]+', 'N', msg)
    msg = re.sub(r'\d+', 'N', msg)
    return msg.strip()[:110]

tot = collections.Counter(); by = collections.defaultdict(collections.Counter)
per = {}
for n in names:
    text = log(n)
    v = verdict(res[n][0], text) if n in res else "NOTRUN"
    per[n] = v
    tot[v] += 1; by[area(n)][v] += 1
order = ["PASS", "FAIL", "BROK", "CONF", "TIMEOUT", "CRASH", "NOTRUN"]
print("LTP syscalls under shimx on QNX 8.0 x86_64: %d tests" % len(names))
print("  " + ", ".join("%s %d" % (k, tot[k]) for k in order))
print()
print("%-22s %5s %5s %5s %5s %7s %5s %6s" % ("area", "PASS", "FAIL", "BROK", "CONF", "TIMEOUT", "CRASH", "NOTRUN"))
for a in sorted(by, key=lambda a: (-sum(by[a].values()), a)):
    c = by[a]
    print("%-22s %5d %5d %5d %5d %7d %5d %6d" % (a, *(c[k] for k in order)))

if causes and logdirs:
    # first TBROK/TFAIL line of each non-passing test, normalised, grouped
    groups = collections.defaultdict(list); confs = collections.defaultdict(list)
    for n in names:
        v = per[n]; text = log(n)
        if v in ("FAIL", "BROK"):
            m = re.search(r'(TBROK|TFAIL)\s*:\s*(?:[\w.]+:\d+: )?([^\n]*)', text)
            key = m.group(1) + ': ' + norm(m.group(2)) if m else v + ': (no TFAIL/TBROK line)'
            groups[key].append(n)
        elif v == "CONF":
            m = re.search(r'TCONF\s*:\s*(?:[\w.]+:\d+: )?([^\n]*)', text)
            confs[norm(m.group(1)) if m else '(no TCONF line)'].append(n)
        elif v in ("TIMEOUT", "CRASH"):
            groups[v].append(n)
    print("\nNon-passing tests grouped by first TFAIL/TBROK message (normalised):")
    for k, v in sorted(groups.items(), key=lambda kv: -len(kv[1])):
        print("%4d  %s\n      %s" % (len(v), k, ' '.join(v[:12]) + (' ...' if len(v) > 12 else '')))
    print("\nCONF (skipped, feature absent) grouped by reason:")
    for k, v in sorted(confs.items(), key=lambda kv: -len(kv[1])):
        print("%4d  %s\n      %s" % (len(v), k, ' '.join(v[:12]) + (' ...' if len(v) > 12 else '')))
    print("\nPer-test verdicts:")
    for n in names:
        print("  %-28s %s" % (n, per[n]))
