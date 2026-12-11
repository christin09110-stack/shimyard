"""Headers that a QNX 8.0 sysroot does not provide.

Used by `__has_include(...)` evaluation. The include rules in the catalogue
carry the user-facing text; this list only answers "does it exist".
"""
from __future__ import annotations

import fnmatch

MISSING = [
    "linux/*", "asm/*", "asm-generic/*", "sys/epoll.h", "sys/eventfd.h", "sys/timerfd.h",
    "sys/signalfd.h", "sys/prctl.h", "sys/sysinfo.h", "sys/vfs.h", "sys/statfs.h",
    "sys/auxv.h", "sys/syscall.h", "sys/fsuid.h", "sys/personality.h", "sys/io.h",
    "sys/klog.h", "sys/capability.h", "sys/random.h", "sys/sendfile.h", "sys/sysmacros.h",
    "sys/ipc.h", "sys/shm.h", "sys/sem.h", "sys/msg.h", "error.h", "execinfo.h", "mcheck.h",
    "printf.h", "gnu/libc-version.h", "argp.h", "obstack.h", "byteswap.h",
    "sysexits.h", "netpacket/packet.h",
]


def header_missing_on_qnx(path: str) -> bool:
    return any(fnmatch.fnmatchcase(path, pat) for pat in MISSING)
