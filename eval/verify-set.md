# verify set 1 (chosen 2026-11-13, before any scan or verify run on them)

These eight C projects were picked, downloaded and committed to this list **before** shimyard
was run on any of them, and before the rules of that iteration were written. The rules added then
(PS222-PS226, PS613) came from misses on tio and nng; none came from this set.
Each project is run through `shimyard verify` once, after that iteration's code is finished; the
numbers are reported as they come out, whatever they are.

Selection rules:
- C, small to medium, real users, in a QNX market (industrial, serial, embedded Linux tooling).
- Not in the qnx-ports `aports` tree or `build-files/ports` (checked by name), and no `__QNX`
  in the source (so nobody has ported it yet).
- Build systems mixed, because verify works differently for each: autotools (release tarballs
  with a generated `configure`; this host has no autoreconf), CMake, Meson.
- Not tio, nng, can-utils, mavlink-router or mosquitto: those five are in-sample now.

| Project | Version / source | Build | Why it is in the set |
|---|---|---|---|
| libmodbus | 3.1.11 release tarball (sha256 a7a2c4f6...) | autotools | Modbus RTU/TCP, the most common industrial protocol library; RS-485 ioctls under configure tests |
| microcom | 2023.09.0 release tarball (ef42184b...) | autotools | small serial/telnet/CAN terminal; termios and SocketCAN |
| libuev | 2.4.1 release tarball (1d171c57...) | autotools | event loop built on epoll, timerfd and signalfd: the hardest Linux-only shape |
| libgpiod | 2.1.3 kernel.org tarball (2be4c0b0...) | autotools | GPIO character-device library: Linux uAPI throughout, expected not to port |
| libevdev | 1.13.3 freedesktop tarball (abf1aace...) | Meson | Linux input-event library; Meson path |
| dtach | 0.9 SourceForge tarball (32e9fd69...) | autotools | tiny pty session tool: openpty/forkpty, the QNX `<unix.h>` case |
| tinyproxy | 1.11.2 release tarball (6a126880...) | autotools | HTTP proxy daemon: sockets, signals, config parsing; a mostly-POSIX control |
| rtl_433 | git tag 25.02 (5cae16f) | CMake | software-radio decoder used on embedded boards; large plain-C codebase, optional deps |

Location on the build host: `qnx/_clones/verify-set/<name>` (tarballs kept in `dl/`).
Port demo: one of these is taken through scan + shims + qcc and run on the QNX 8.0 QEMU target
(results/port-demo/); it is chosen after verify, by size and by how much of it shimyard's advice covers.

## Status after run 3 (2026-11-13)

Run 3 (`results/verify-set/run3/`) is **frozen** as this set's out-of-sample result and is in the
README as it came out: 6 of 8 scored, pooled recall 7.8% (16/204), precision 10.5% (4/38 rule+file
groups). Two projects (libgpiod, libuev) were unscorable and one (tinyproxy) showed 0 errors because
of verify bugs, not scanner behaviour; those bugs are fixed after the freeze. From here on these
eight projects are **development data**: rules and verify fixes are tuned on them, and any new
out-of-sample number comes from `eval/verify-set-2.md`, chosen before anything is run on it.
