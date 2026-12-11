"""Locate the QNX SDP 8.0 install and run qcc against it.

Used by `shimyard verify` and by tools/sdk_audit.py. Nothing here is needed for `shimyard scan`.
The SDK is found from, in order: $SHIMYARD_QNX_SDK, the environment of a shell that already
sourced qnxsdp-env.sh ($QNX_HOST and $QNX_TARGET), then ~/qnx800.
"""
from __future__ import annotations

import os
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path

TARGETS = {"x86_64": "gcc_ntox86_64", "aarch64le": "gcc_ntoaarch64le"}
# `shimyard verify` target: x86_64 unless SHIMYARD_ARCH=aarch64le
VERIFY_ARCH = os.environ.get("SHIMYARD_ARCH", "x86_64")
if VERIFY_ARCH not in TARGETS:
    raise SystemExit(f"SHIMYARD_ARCH must be one of {', '.join(TARGETS)}")
TOOL = {"x86_64": "ntox86_64", "aarch64le": "ntoaarch64"}[VERIFY_ARCH]          # ntox86_64-gcc, ...
TRIPLET = {"x86_64": "x86_64-pc-nto-qnx8.0.0", "aarch64le": "aarch64-unknown-nto-qnx8.0.0"}[VERIFY_ARCH]
CPU = {"x86_64": "x86_64", "aarch64le": "aarch64"}[VERIFY_ARCH]


@dataclass
class Sdk:
    base: Path
    host: Path
    target: Path
    env: dict = field(repr=False, default_factory=dict)

    @property
    def qcc(self) -> str:
        return str(self.host / "usr/bin/qcc")

    @property
    def include(self) -> Path:
        return self.target / "usr/include"

    def libdirs(self, arch: str = VERIFY_ARCH) -> list[Path]:
        return [self.target / arch / "lib", self.target / arch / "usr/lib"]

    def nm(self, arch: str = VERIFY_ARCH) -> str:
        return str(self.host / f"usr/bin/{TOOL if arch == VERIFY_ARCH else 'nto' + arch.removesuffix('le')}-nm")

    def version(self, arch: str = VERIFY_ARCH) -> str:
        """qcc version and the variant actually used for `arch`, e.g. '12.2.0,gcc_ntoaarch64le'.
        (`qcc -V` marks x86_64 as its default; printing that line named the wrong compiler.)"""
        r = subprocess.run([self.qcc, "-V"], capture_output=True, text=True, env=self.env)
        for ln in (r.stdout + r.stderr).splitlines():
            words = ln.split()
            if words and words[0].endswith("," + TARGETS[arch]):
                return words[0]
        return ""

    def run_qcc(self, args: list[str], cwd: str | None = None, timeout: int = 120):
        return subprocess.run([self.qcc, *args], capture_output=True, text=True, env=self.env,
                              cwd=cwd, timeout=timeout)

    def compile_snippet(self, code: str, *, lang: str = "c", arch: str = "x86_64",
                        flags: tuple = (), link: bool = False, libs: tuple = ()) -> tuple[bool, str]:
        """Compile (and optionally link) a small source string. Returns (ok, diagnostics)."""
        with tempfile.TemporaryDirectory(prefix="shimyard-probe-") as d:
            src = Path(d) / ("probe.cpp" if lang == "c++" else "probe.c")
            src.write_text(code)
            variant = TARGETS[arch] + ("_cxx" if lang == "c++" else "")
            out = Path(d) / ("probe" if link else "probe.o")
            args = [f"-V{variant}", *flags, str(src), "-o", str(out)]
            if not link:
                args.insert(1, "-c")
            args += [f"-l{x}" for x in libs]
            r = self.run_qcc(args, cwd=d)
            return r.returncode == 0, (r.stdout + r.stderr).replace(str(src), "probe.c")


# sanitizer runtimes intercept libc names; exporting them there says nothing about libc
SKIP_LIBS = ("libasan", "libubsan", "libtsan", "liblsan", "libhwasan")


def library_exports(sdk: Sdk, arch: str = VERIFY_ARCH) -> dict[str, list[str]]:
    """symbol -> SDK libraries that define it (shared objects; static archives with no .so)."""
    libs = []
    for d in sdk.libdirs(arch):
        sos = {p.name[:-3] for p in d.glob("lib*.so")}
        for p in sorted(d.iterdir()):
            if p.name.startswith(SKIP_LIBS):
                continue
            if p.name.endswith(".so") and p.exists():
                libs.append((p, ["-D", "--defined-only"]))
            elif p.suffix == ".a" and p.name[:-2] not in sos and not p.name.endswith("S.a"):
                libs.append((p, ["--defined-only"]))

    def run(item):
        p, flags = item
        r = subprocess.run([sdk.nm(arch), *flags, str(p)], capture_output=True, text=True, env=sdk.env)
        return p.name, nm_defined(r.stdout)

    out: dict[str, set[str]] = {}
    with ThreadPoolExecutor(8) as ex:
        for name, syms in ex.map(run, libs):
            for s in syms:
                out.setdefault(s, set()).add(name)
    return {k: sorted(v) for k, v in out.items()}


def nm_defined(text: str) -> set[str]:
    """Global/weak defined symbol names from `nm` output (version suffixes stripped)."""
    syms = set()
    for ln in text.splitlines():
        parts = ln.split()
        if len(parts) >= 3 and parts[1] != "U" and (parts[1].isupper() or parts[1] in "wvi"):
            syms.add(parts[2].split("@")[0])
    return syms


def _env_from_script(script: Path) -> dict:
    """Environment after sourcing qnxsdp-env.sh in bash (the script itself only sets variables)."""
    r = subprocess.run(["bash", "-c", f'source "{script}" >/dev/null 2>&1 && env -0'],
                       capture_output=True, timeout=30)
    env = {}
    for item in r.stdout.split(b"\0"):
        k, sep, v = item.decode(errors="replace").partition("=")
        if sep:
            env[k] = v
    return env


def find_sdk() -> Sdk | None:
    cands = []
    if os.environ.get("SHIMYARD_QNX_SDK"):
        cands.append(Path(os.environ["SHIMYARD_QNX_SDK"]).expanduser())
    if os.environ.get("QNX_TARGET") and os.environ.get("QNX_HOST"):
        cands.append(Path(os.environ["QNX_TARGET"]).parent.parent)
    cands.append(Path.home() / "qnx800")
    for base in cands:
        script = base / "qnxsdp-env.sh"
        if not script.is_file():
            continue
        env = _env_from_script(script)
        host, target = env.get("QNX_HOST"), env.get("QNX_TARGET")
        if not host or not target or not (Path(host) / "usr/bin/qcc").exists():
            continue
        return Sdk(base=base, host=Path(host), target=Path(target), env=env)
    return None


NO_SDK_MESSAGE = (
    "shimyard verify needs the QNX SDP 8.0 toolchain and could not find it.\n"
    "Install QNX SDP 8.0 (QNX Software Center) and then either source qnxsdp-env.sh,\n"
    "set SHIMYARD_QNX_SDK=/path/to/qnx800, or install it at ~/qnx800.\n"
    "`shimyard scan` works without the SDK.\n"
)
