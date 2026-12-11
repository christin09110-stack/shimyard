"""Search dev-split hunks for a regex and print the patches that match.

Usage: python corpus/evidence.py corpus/data/aports-index.json '<regex>' [--split dev]
Only the dev split is searched by default: rules are written from dev
patches, and the held-out packages stay unseen until evaluation.
"""
import json, re, sys

idx, pat = sys.argv[1], re.compile(sys.argv[2])
split = sys.argv[4] if len(sys.argv) > 4 and sys.argv[3] == "--split" else "dev"
for p in json.load(open(idx))["packages"]:
    if p["split"] != split:
        continue
    for pa in p["patches"]:
        hits = 0
        for f in pa["files"]:
            for h in f["hunks"]:
                if any(pat.search(l[1:]) for l in h["lines"] if l[:1] in "+-"):
                    hits += 1
        if hits:
            print(f"aports:{p['repo']}/{p['pkg']}/{pa['name']}\t{hits}")
