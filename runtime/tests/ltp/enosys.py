"""Rank syscalls that cost LTP tests by returning ENOSYS under shimx.
usage: python3 enosys.py logs_dir[,logs_dir2...]
Counts each test once per syscall name found in a TFAIL/TBROK line with ENOSYS, or a TCONF
'__NR_<name> not supported' line (LTP's verdict when a syscall returns ENOSYS)."""
import collections, os, re, sys
hits = collections.defaultdict(set)
for d in sys.argv[1].split(','):
    for f in os.listdir(d):
        t = open(os.path.join(d, f), errors='replace').read(); n = f[:-4]
        for m in re.finditer(r'__NR_(\w+) not supported', t): hits[m.group(1)].add(n)
        for m in re.finditer(r'^[^\n]*(?:TFAIL|TBROK|TCONF)[^\n]*(?:ENOSYS|Function not implemented)[^\n]*$', t, re.M):
            s = re.search(r'(?:TFAIL|TBROK|TCONF)\s*:\s*(?:[\w.]+:\d+: )?(?:[^\n]*?\b)?([a-z_0-9]+)\(', m.group(0))
            hits[s.group(1) if s else '?'].add(n)
for k, v in sorted(hits.items(), key=lambda kv: -len(kv[1])):
    print("%4d  %-22s %s" % (len(v), k, ' '.join(sorted(v)[:10]) + (' ...' if len(v) > 10 else '')))
