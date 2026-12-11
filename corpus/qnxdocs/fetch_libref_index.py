"""Build an index of every function/structure title in the QNX 8.0 C Library
Reference by fetching one page per letter and reading its navigation list.

Usage: python fetch_libref_index.py > ../../src/shimyard/data/qnx80_libref.tsv
"""
import html, re, sys, urllib.request

BASE = "https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/"
SEED = {"a": "abort", "b": "basename", "c": "calloc", "d": "daemon", "e": "errno",
        "f": "fopen", "g": "getenv", "h": "hypot", "i": "inotify_init", "j": "j0",
        "k": "kill", "l": "labs", "m": "malloc", "n": "nanosleep", "o": "open",
        "p": "printf", "q": "qsort", "r": "read", "s": "sprintf", "t": "time",
        "u": "umask", "v": "va_arg", "w": "write", "x": "xdr", "y": "y0", "z": "zero"}
LINK = re.compile(r'href="[./]*com\.qnx\.doc\.neutrino\.lib_ref/topic/([a-z_]+)/([^"#]+)\.html"[^>]*>(.*?)</a>', re.S)

seen = {}
for letter, page in SEED.items():
    try:
        body = urllib.request.urlopen(BASE + f"{letter}/{page}.html", timeout=30).read().decode("utf-8", "replace")
    except Exception as e:
        print(f"# {letter}: seed {page} failed: {e}", file=sys.stderr)
        continue
    for folder, fname, text in LINK.findall(body):
        title = html.unescape(re.sub(r"<[^>]+>", "", text)).strip()
        for name in re.split(r",\s*", title):
            name = name.strip().rstrip("()").strip()
            if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name):
                seen.setdefault(name, f"{BASE}{folder}/{fname}.html")
print("# QNX SDP 8.0 C Library Reference index, scraped from qnx.com navigation")
for k in sorted(seen, key=str.lower):
    print(f"{k}\t{seen[k]}")
print(f"# {len(seen)} names", file=sys.stderr)
