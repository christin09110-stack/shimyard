# mavlink-router on QNX 8.0: every change, and where it came from

Source: mavlink-router `5e38c7a32391a1ba75cde05c61825257ad617411` (submodule mavlink_c_library_v2 `052b857`),
clean checkout. Scanner: portscout `4c0e49b` (`1-scan.txt`: 37 errors, 6 warnings, 11 rules).
Source edits are all in `manual.patch` (8 files); hand-written support files are in `manual-files/`.
Build logs: `3-build-0` (unmodified), `3-build-1` (PS613 only), `3-build-2` (shims, no source edits), `3-build-3-final`.

"Finding" = portscout named this file and line and its fix text describes the change.
"Shim" = code `portscout shims` generated, used unchanged. "Manual" = I wrote it; whether portscout reported the place is stated.

| # | Change | Where | Source |
|---|---|---|---|
| 1 | `find_library('rt', required: host_machine.system() != 'qnx')` | meson.build:27 | Finding PS613 (meson.build:27). The unmodified configure failed exactly here (`3-build-0`). |
| 2 | `CRTSCTS` -> `IHFLOW\|OHFLOW` | endpoint.cpp:849/851/895 | Shim: qnx_compat.h (PS224), via `-include` |
| 3 | `program_invocation_short_name` -> `getprogname()` | main.cpp:92 | Shim: qnx_compat.h (PS203) |
| 4 | timerfd (all of mainloop's timeouts: the 1 s `-r` stats timer, log aggregation, UDP no-message timer) | mainloop.cpp:23/513/549 | Shim: qnx_timerfd.h + qnx_timerfd.c linked with `-Wl,--wrap=close` (PS104). Plus a 1-line hand-written `sys/timerfd.h` forwarder so the source include stays. |
| 5 | `-lsocket` | link line | Shim link line (PS604; the finding pointed at examples/arm-authorizer.cpp, but the link line is project-wide) |
| 6 | epoll -> a hand-written level-triggered epoll on `poll()` (`qnx_include/sys/epoll.h` + `qnx_epoll.c`, 150 lines) | mainloop.cpp, endpoint.cpp (unchanged) | Manual, at places portscout reported (PS101, all 7 lines). portscout's fix text says "switch to poll() or link the qnx-ports epoll shim"; neither is generated. Its link line suggests `-lepoll`, which is not in the SDK. |
| 7 | `asm/termbits.h` guarded, `<termios.h>` on QNX | comm.h:21 | Finding PS111 (comm.h:21) |
| 8 | `asm/ioctls.h` guarded | common/util.h:69 | Finding PS111 (util.h:69) |
| 9 | `linux/serial.h` guarded, `qnx_serial.h` included | endpoint.cpp:30 | Finding PS111 (endpoint.cpp:30) |
| 10 | `termios2`/`TCGETS2`/`TCSETS2`/`BOTHER` -> `qnx_serial_set_speed()`, `qnx_serial_set_rtscts()`, `tcgetattr`/`tcsetattr` | endpoint.cpp set_speed, set_flow_control, open | Finding PS124 (14 lines) + Shim qnx_serial.h. The `#ifdef` branches are hand-written. |
| 11 | `serial_struct`/`ASYNC_LOW_LATENCY` block under `#ifdef __linux__`; `ioctl(TCFLSH)` -> `tcflush()` | endpoint.cpp ~920-945 | Finding PS124 (same rule; low latency has no POSIX form, as its fix text says) |
| 12 | `<endian.h>` -> `<net/netbyte.h>` | tlog.cpp:21 | Finding PS205 (tlog.cpp:21, 72) |
| 13 | `#include <sys/socket.h>`, `<netinet/in.h>` added | mainloop.cpp | Manual, NOT reported. glibc reaches them through other headers; QNX does not (`socket`, `AF_INET6`, `SOCK_NONBLOCK` undeclared). |
| 14 | `bzero` -> `memset` (`#define` in hand-written `qnx_port.h`, `-include`) | endpoint.cpp:918/1121/1496, ulog.cpp:47/84 | Manual, NOT reported. QNX 8.0 has no bzero() in any SDK header. |
| 15 | `FASYNC` -> `O_ASYNC` | endpoint.cpp:1308/1686 | Manual, NOT reported (QNX defines FASYNC only in `<unix.h>`). |
| 16 | `IPV6_ADD_MEMBERSHIP` defined as `IPV6_JOIN_GROUP` when missing | endpoint.cpp:1212 | Manual, NOT reported. |
| 17 | xtermios.cpp: `c_cc` size static_assert and the 32-entry Linux c_cc table skipped; `XCASE`/`ECHOPRT` dropped | common/xtermios.cpp:32/49 | Manual, NOT reported (QNX `c_cc` has a different size and order). |
| 18 | log.cpp: expand `%m` to `strerror(errno)` before vsnprintf | common/log.cpp | Manual, NOT reported. Found at run time: QNX printf prints `%m` literally ("Could not open conf file ... (%m)" in the first run). Compiles cleanly, so only a rule can catch it. |

Counts: 18 changes. 7 from findings at the exact place (1, 7-12; 10 and 11 also use a shim), 4 by generated
shims alone (2-5), 1 manual at places portscout did report (6, epoll), 6 manual at places it did not report
(13-18). Of the compile/configure failures seen in `3-build-*`, the ones portscout did not predict are
13-17; 18 is a run-time difference.

Not changed: examples/ (not built; portscout reported strchrnul and timerfd there, and `bzero` there is missed too),
the gtest test programs (host gtest was picked up by the cross configure; built only `src/mavlink-routerd`).
