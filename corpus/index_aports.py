"""Index qnx-ports/aports: packages, upstream sources, and every patch hunk.

Usage:
  python corpus/index_aports.py <path-to-aports-clone> corpus/data/aports-index.json

The split into rule-authoring ("dev") and evaluation ("heldout") sets is
made here, by package name, so no package ever has patches on both sides.
"""
from __future__ import annotations

import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from apkbuild import read_apkbuild, source_urls  # noqa: E402
from patchparse import parse_patch  # noqa: E402

QNX_MARK = re.compile(r"qnx|__nto|nto-qnx|_NTO_|QNXNTO", re.I)
HELDOUT_FRACTION = 0.4


def split_of(pkg: str) -> str:
    h = int(hashlib.sha256(pkg.encode()).hexdigest()[:8], 16)
    return "heldout" if (h % 1000) < HELDOUT_FRACTION * 1000 else "dev"


def is_qnx_fork(urls: list[str]) -> bool:
    return any("github.com/qnx-ports/" in u or "/qnx-" in u.split("/")[-1] for u in urls)


def main(aports: str, out: str) -> None:
    root = Path(aports)
    commit = subprocess.run(["git", "-C", aports, "rev-parse", "HEAD"],
                            capture_output=True, text=True).stdout.strip()
    pkgs = []
    for repo in ("core", "extra"):
        for d in sorted((root / repo).iterdir()):
            apk = d / "APKBUILD"
            if not apk.is_file():
                continue
            env = read_apkbuild(apk.read_text(errors="replace"))
            urls = source_urls(env)
            patches = []
            for p in sorted(d.glob("*.patch")):
                text = p.read_text(errors="replace")
                name_marked = bool(QNX_MARK.search(p.name))
                files = []
                for fp in parse_patch(text):
                    hunks = []
                    for h in fp.hunks:
                        body = "\n".join(h.added + h.removed)
                        hunks.append({
                            "old_start": h.old_start, "old_len": h.old_len,
                            "new_start": h.new_start, "new_len": h.new_len,
                            "lines": h.lines,
                            "qnx_marked": name_marked or bool(QNX_MARK.search(body)),
                        })
                    files.append({"old_path": fp.old_path, "new_path": fp.new_path,
                                  "hunks": hunks})
                patches.append({"name": p.name, "qnx_named": name_marked,
                                "qnx_marked_text": bool(QNX_MARK.search(text)),
                                "files": files})
            pkgs.append({
                "pkg": d.name, "repo": repo,
                "pkgname": env.get("pkgname", d.name), "pkgver": env.get("pkgver"),
                "source_urls": urls, "source_raw": env.get("source", env.get("source__raw")),
                "builddir": env.get("builddir", env.get("builddir__raw")),
                "qnx_fork_source": is_qnx_fork(urls),
                "split": split_of(d.name),
                "patches": patches,
            })
    data = {"aports_commit": commit, "heldout_fraction": HELDOUT_FRACTION, "packages": pkgs}
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    Path(out).write_text(json.dumps(data, indent=1))
    with_p = [p for p in pkgs if p["patches"]]
    n_patch = sum(len(p["patches"]) for p in pkgs)
    n_hunk = sum(len(f["hunks"]) for p in pkgs for pa in p["patches"] for f in pa["files"])
    print(f"packages={len(pkgs)} with_patches={len(with_p)} patches={n_patch} hunks={n_hunk}")
    for s in ("dev", "heldout"):
        sp = [p for p in with_p if p["split"] == s]
        print(f"  {s}: packages_with_patches={len(sp)} "
              f"qnx_fork_source={sum(p['qnx_fork_source'] for p in sp)}")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
