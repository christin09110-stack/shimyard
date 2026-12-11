# verify set 4 (chosen 2026-11-14, before any scan or verify run on them)

Sets 1-3 are scored and are now development data for the scanner (set 3 led to nothing in the
scanner) and, through the knock-on rule, for the scorer. This set gives the out-of-sample number
for the scanner and scorer at the commit that adds this file. The projects were picked, downloaded
and unpacked, and this file was committed **before** shimyard (scan, verify or shims) ran on any
of them. The run uses a git worktree checked out at this commit (`PYTHONPATH=<worktree>/src`),
so later edits in the working tree cannot reach it. Each project goes through `shimyard verify`
**once**; the numbers go into the README as they come out.

Scoring rules, fixed now:
- Recall per root cause is the headline, with the knock-on rule of `src/shimyard/verify_cascade.py`
  (v2, committed at e0edcfe) in force. Per-error and line-level recall are reported next to it.
- A project is scored only if host gcc compiles at least 80% of its units (`MIN_BASELINE`), as for
  sets 1-3 (libubox in set 3 fell under this rule). An unscored project is listed with the reason.
- Pooled numbers add counts over scored projects.

Selection rules (as for sets 1-3):
- C, small to medium, real users, in a QNX market (networking, time sync, embedded tools).
- Not in qnx-ports `aports` or `build-files/ports` (checked by name: chrony was dropped for that
  reason), and no `__QNX__`/`__QNXNTO__` in the source (grep only: libcoap 4.3.5 was dropped for
  that reason, 2 files).
- Release tarballs with a generated `configure` where the project is autotools.
- None of the 28 projects already used (5 in-sample, 8 + 8 + 6 in sets 1-3, mavlink-router).

| Project | Version / source | Build | Why it is in the set |
|---|---|---|---|
| linuxptp | v4.4 GitHub tag tarball (sha256 61757bc0...) | Makefile (units per file) | IEEE 1588 PTP daemon: time sync on industrial and automotive Ethernet; PHC and SO_TIMESTAMPING, expected hard |
| smcroute | 2.5.7 release tarball (7d2c83e1...) | autotools | static multicast routing daemon: raw sockets, multicast routing API |
| mdnsd | 0.12 release tarball (1af8742a...) | autotools | small mDNS/DNS-SD responder for embedded devices |
| ssdp-responder | 2.0 release tarball (d8888f2a...) | autotools | SSDP (UPnP discovery) responder for embedded devices |
| libite | 2.6.1 release tarball (d0a73fa4...) | autotools | BSD/Linux helper library (strlcpy, pidfile, tree macros) used by embedded daemons |
| memtester | 4.7.1 tarball (e427de66...) | Makefile (units per file) | userspace RAM tester used in board bring-up; mlock, mmap of /dev/mem |
| netcalc | 2.1.7 release tarball (7300ceac...) | autotools | IPv4/IPv6 subnet calculator: socket address APIs, small |

Location on the build host: `qnx/_clones/verify-set-4/<name>` (tarballs in `dl/`).
Configure arguments: none for every project.
Command (from the frozen worktree): `tools/run_verify_set.sh ../_clones/verify-set-4
results/verify-set-4/run1 linuxptp-4.4 smcroute-2.5.7 mdnsd-0.12 ssdp-responder-2.0 libite-2.6.1
memtester-4.7.1 netcalc-2.1.7`.
