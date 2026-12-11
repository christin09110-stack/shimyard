"""Download and unpack the pristine upstream source of each indexed package.

Usage:
  python corpus/fetch_upstream.py corpus/data/aports-index.json <cache-dir> [--zero-patch N]

Only C/C++ sources, headers and build files are unpacked (that is all the
scanner reads), which keeps the cache small. Archives are unpacked with
tarfile's 'data' filter, so absolute paths, links out of the tree and
device files are refused. Progress is appended to <cache-dir>/fetch.jsonl
as each package finishes, so an interrupted run can resume.
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import tarfile
import urllib.request
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

MAX_BYTES = 120 * 1024 * 1024
KEEP_SUFFIX = (".c", ".h", ".cc", ".cpp", ".cxx", ".hpp", ".hh", ".hxx", ".ipp", ".inl",
               ".m4", ".ac", ".am", ".in", ".cmake", ".mk", ".mak", ".build", ".txt",
               ".sh", ".options")
KEEP_NAMES = ("Makefile", "GNUmakefile", "makefile", "CMakeLists.txt", "configure.ac",
              "configure.in", "configure", "meson.build", "meson_options.txt",
              "meson.options", "config.sub", "config.guess", "ltmain.sh", "SConstruct",
              "SConscript", "BUILD", "BUILD.bazel", "Kbuild", "GNUmakefile.in")
ARCHIVE_EXT = (".tar.gz", ".tgz", ".tar.xz", ".txz", ".tar.bz2", ".tbz2", ".tar.zst",
               ".tar.lz", ".zip", ".tar")


def wanted(name: str, patched: set[str]) -> bool:
    base = name.rsplit("/", 1)[-1]
    if base in KEEP_NAMES or base.endswith(KEEP_SUFFIX):
        return True
    return any(name.endswith("/" + p) or name == p for p in patched)


def pick_url(urls: list[str]) -> str | None:
    for u in urls:
        if u.lower().split("?")[0].endswith(ARCHIVE_EXT):
            return u
    return None


def download(url: str, dest: Path) -> str:
    if dest.exists() and dest.stat().st_size > 0:
        return "cached"
    req = urllib.request.Request(url, headers={"User-Agent": "portscout-corpus/0.1"})
    with urllib.request.urlopen(req, timeout=60) as r:
        n = int(r.headers.get("Content-Length") or 0)
        if n > MAX_BYTES:
            raise RuntimeError(f"too large ({n} bytes)")
        tmp = dest.with_suffix(dest.suffix + ".part")
        got = 0
        with open(tmp, "wb") as f:
            while True:
                b = r.read(1 << 16)
                if not b:
                    break
                got += len(b)
                if got > MAX_BYTES:
                    f.close()
                    tmp.unlink()
                    raise RuntimeError("too large (stream)")
                f.write(b)
        tmp.rename(dest)
    return "downloaded"


def unpack(archive: Path, dest: Path, patched: set[str]) -> int:
    dest.mkdir(parents=True, exist_ok=True)
    n = 0
    name = archive.name.lower()
    if name.endswith(".zip"):
        with zipfile.ZipFile(archive) as z:
            for info in z.infolist():
                fn = info.filename
                if info.is_dir() or fn.startswith("/") or ".." in fn.split("/"):
                    continue
                if wanted(fn, patched):
                    z.extract(info, dest)
                    n += 1
        return n
    if name.endswith((".tar.zst", ".tar.lz")):
        raise RuntimeError("unsupported compression")
    with tarfile.open(archive) as t:
        members = [m for m in t.getmembers() if m.isfile() and wanted(m.name, patched)]
        t.extractall(dest, members=members, filter="data")
        n = len(members)
    return n


def patched_paths(pkg: dict) -> set[str]:
    out = set()
    for pa in pkg["patches"]:
        for f in pa["files"]:
            p = f["old_path"] if f["old_path"] != "/dev/null" else f["new_path"]
            parts = p.split("/")
            if len(parts) > 1:
                out.add("/".join(parts[1:]))
    return out


def work(pkg: dict, cache: Path) -> dict:
    rec = {"pkg": pkg["pkg"], "split": pkg["split"]}
    url = pick_url(pkg["source_urls"])
    if pkg["qnx_fork_source"]:
        rec["status"] = "skip-qnx-fork"
        return rec
    if not url:
        rec["status"] = "skip-no-archive"
        return rec
    rec["url"] = url
    arch_dir = cache / "archives"
    arch_dir.mkdir(parents=True, exist_ok=True)
    fname = pkg["pkg"] + "__" + url.rstrip("/").split("/")[-1].split("?")[0]
    archive = arch_dir / fname
    try:
        rec["download"] = download(url, archive)
        dest = cache / "src" / pkg["pkg"]
        if not (dest / ".unpacked").exists():
            rec["files"] = unpack(archive, dest, patched_paths(pkg))
            (dest / ".unpacked").write_text(url)
        rec["status"] = "ok"
    except Exception as e:  # recorded, not hidden: shows up in eval coverage
        rec["status"] = "error"
        rec["error"] = f"{type(e).__name__}: {e}"[:300]
    return rec


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("index")
    ap.add_argument("cache")
    ap.add_argument("--zero-patch", type=int, default=60,
                    help="also fetch this many packages that needed no patches")
    ap.add_argument("--jobs", type=int, default=6)
    a = ap.parse_args()
    cache = Path(a.cache)
    cache.mkdir(parents=True, exist_ok=True)
    data = json.load(open(a.index))
    pkgs = [p for p in data["packages"] if p["patches"]]
    zero = sorted((p for p in data["packages"] if not p["patches"] and not p["qnx_fork_source"]
                   and pick_url(p["source_urls"])), key=lambda p: p["pkg"])
    # deterministic sample, spread across the alphabet
    if a.zero_patch and zero:
        step = max(1, len(zero) // a.zero_patch)
        pkgs += zero[::step][: a.zero_patch]
    log = cache / "fetch.jsonl"
    done = set()
    if log.exists():
        for line in log.read_text().splitlines():
            r = json.loads(line)
            if r.get("status") in ("ok", "skip-qnx-fork", "skip-no-archive"):
                done.add(r["pkg"])
    todo = [p for p in pkgs if p["pkg"] not in done]
    print(f"{len(pkgs)} packages, {len(todo)} to fetch", flush=True)
    with ThreadPoolExecutor(a.jobs) as ex, open(log, "a") as out:
        for rec in ex.map(lambda p: work(p, cache), todo):
            out.write(json.dumps(rec) + "\n")
            out.flush()
            print(rec["pkg"], rec["status"], rec.get("error", ""), flush=True)


if __name__ == "__main__":
    sys.exit(main())
