# verify set 2 (chosen 2026-11-13, before any scan or verify run on them)

The first verify set (`eval/verify-set.md`) was scored once (run 3, frozen in the README) and has
since been used as development data: verify bugs were fixed and rules added from its misses. This
second set is the new out-of-sample test. These projects were picked, downloaded and this file
committed **before** shimyard (scan, verify or shims) was run on any of them, and before anyone
read their verify output. Each is run through `shimyard verify` **once**, on the scanner as
committed after the next iteration of rule work; the numbers go into the README as they come out.

Selection rules (same as set 1):
- C, small to medium, real users, in a QNX market (serial, networking, industrial/IoT messaging).
- Not in qnx-ports `aports` or `build-files/ports` (checked by name), and no `__QNX__`/`__QNXNTO__`
  in the project's own source (checked with grep only, nothing else read).
- Mixed build systems: autotools (release tarballs with a generated `configure`), CMake, Meson.
- None of the 13 projects already used (5 in-sample + 8 in set 1).

| Project | Version / source | Build | Why it is in the set |
|---|---|---|---|
| libserialport | 0.1.2 sigrok tarball (sha256 5deb92b5...) | autotools | cross-platform serial-port library; Linux backend uses sysfs, termios2, `linux/serial.h` |
| socat | 1.8.0.3 tarball (a9f9eb6c...) | autotools | relay for sockets, ptys, serial lines; wide POSIX and Linux socket options |
| lldpd | 1.0.19 tarball (f87df316...) | autotools | LLDP daemon for network equipment; netlink and privilege separation (bundled libevent has `__QNX__`; lldpd's own code does not) |
| ethtool | 6.11 kernel.org tarball (8d91f5c7...) | autotools | NIC configuration tool: Linux ioctls/netlink throughout, expected not to port |
| paho.mqtt.c | v1.3.14 git (`2150ba2`) | CMake | Eclipse MQTT client library, common on embedded gateways |
| nanomsg | 1.2.1 git (`fc3f684`) | CMake | scalability-protocols messaging library (nng's predecessor) with its own epoll/kqueue poller |
| libmpdclient | 2.22 musicpd.org tarball (eac15b82...) | Meson | small client library for a networked daemon; sockets, a plain-POSIX control |
| iputils | 20240905 git (`10b5078`) | Meson | ping/arping/tracepath: raw sockets, Linux capabilities and socket options |

Dropped while choosing, before anything was run: **libcoap** v4.3.5 (CMake) has `__QNXNTO__`
branches in `src/coap_net.c` and `src/coap_io.c`, so someone has already ported parts of it;
nanomsg (decided as the next CMake candidate before checking it) replaced it.

Location on the build host: `qnx/_clones/verify-set-2/<name>` (tarballs in `dl/`).
Configure arguments are decided the way set 1's were: only to switch off optional dependencies the
host does not have (tests, docs), recorded next to the result.

Configure arguments, fixed before the run (tests and docs off only): iputils `-DBUILD_MANS=false
-DSKIP_TESTS=true`; libmpdclient `-Ddocumentation=false`; paho.mqtt.c `-DPAHO_ENABLE_TESTING=OFF`;
nanomsg `-DNN_TESTS=OFF -DNN_ENABLE_DOC=OFF`; the autotools projects none. Scanner frozen for the
run at the commit that adds this paragraph. Command: `tools/run_verify_set.sh` into
`results/verify-set-2/run1/`.

## Result (run 1, 2026-11-13, scanner a6b4cef)

6 of 8 scored (ethtool and iputils: host baseline under 80%). Pooled recall 37.2% (54/145), of which
20.0% (29/145) is line-level; precision 40.0% per rule+file (10/25), 88.2% per finding (135/153).
Reported in the README as produced. One verify artefact found by this run (lldpd: 61 errors outside
the tree recorded as compiler-driver errors) was fixed afterwards; the run is not repeated.
