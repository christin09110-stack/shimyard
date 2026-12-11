# verify set 3 (chosen 2026-11-14, before any scan or verify run on them)

Sets 1 and 2 have been scored once each and are now development data (set 2's misses led to
PS229-PS235; the mavlink-router port led to PS236-PS238). This third set gives a new out-of-sample
number for the scanner and scorer of that iteration. The projects below were picked, downloaded and unpacked,
and this file was committed **before** shimyard (scan, verify or shims) ran on any of them.
**The scanner and scorer are frozen at the commit that adds this file** (same commit, as the
review of set 1 asked); each project goes through `shimyard verify` **once**, and the numbers
go into the README as they come out, whatever they are.

Selection rules (as for sets 1 and 2):
- C, small to medium, real users, in a QNX market (networking, industrial buses, embedded tools).
- Not in qnx-ports `aports` or `build-files/ports` (checked by name: picocom and minicom were
  dropped for that reason), and no `__QNX__`/`__QNXNTO__` in the source (grep only).
- Release tarballs with a generated `configure` where the project is autotools; CMake from git.
- None of the 22 projects already used (5 in-sample + 8 in set 1 + 8 in set 2 + mavlink-router).

| Project | Version / source | Build | Why it is in the set |
|---|---|---|---|
| iperf3 | 3.17.1 tarball (sha256 84404ca8...) | autotools | network throughput tool used on embedded targets; sockets, timers, CPU affinity |
| libmnl | 1.0.5 netfilter.org tarball (274b9b91...) | autotools | minimal Netlink library: Linux kernel API throughout, expected not to port |
| libnl | 3.10.0 tarball (49b3e223...) | autotools | Netlink protocol library (routing, links, genl): expected not to port |
| i2c-tools | 4.4 kernel.org tarball (8b15f0a8...) | Makefile (units per file) | I2C bus utilities on `linux/i2c-dev.h`: a sensor-bring-up tool QNX users ask for |
| libubox | OpenWrt git (`a396f38`) | CMake | event loop (epoll), timers, blob/ulog helpers used across OpenWrt |
| mbusd | v0.5.3 git (`c91a1ed`) | CMake | Modbus TCP to RTU gateway: serial port settings plus TCP server, industrial |

Dropped while choosing, before anything was run: libsocketcan (git has no generated `configure`;
running autogen would be a build change of ours).

Location on the build host: `qnx/_clones/verify-set-3/<name>` (tarballs in `dl/`).
Configure arguments, fixed now (optional dependencies the host lacks, examples, docs only):
libubox `-DBUILD_LUA=OFF,-DBUILD_EXAMPLES=OFF`; libnl `--disable-cli` is NOT used (cli is part of
the package); everything else none.
Command: `tools/run_verify_set.sh ../_clones/verify-set-3 results/verify-set-3/run1 iperf-3.17.1
libmnl-1.0.5 libnl-3.10.0 i2c-tools-4.4 libubox:-DBUILD_LUA=OFF,-DBUILD_EXAMPLES=OFF mbusd`.

## An aborted first attempt (recorded, not used)

The first launch of the command above ran from the working tree, where shimyard is installed in
editable mode. Scanner edits made in the working tree during the run (PS604 anchoring on product
code, `std::bind` no longer read as `bind()`) would have reached the projects started after them,
so the frozen-scanner condition no longer held. It was stopped after iperf3 and libmnl had
written output; those files were moved, unread, to `results/verify-set-3/aborted-run/` and are not
scored. The run that counts is from a git worktree checked out at the pre-registration commit
`cf83b6e` (`PYTHONPATH=<worktree>/src`), into `results/verify-set-3/run1/`.
