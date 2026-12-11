# Earlier results, moved out of the README

## shimyard verify, as first reported (sets 1 and 2)

Moved here from the README, unchanged, so the README can lead with the re-scored
numbers. These tables use the earlier per-error scorer: recall per error, PS227 credited by message regex
anywhere in the project. The cause-level re-scoring of the same frozen runs is in `eval/RESULTS.md` and in
`results/verify-set/rescored-run3/TABLE.md` and `results/verify-set-2/rescored/TABLE.md`.

**Out of sample: the pre-registered verify set, run 3 (frozen).** Eight C projects chosen and
committed in `eval/verify-set.md` before shimyard touched them; nobody has ported them to QNX.
This is the honest out-of-sample number and it is poor. It is kept as it came out
(`results/verify-set/run3/`); later work treats these eight as development data.

| Project | Build | Units (qcc ok / host ok) | QNX-only errors | Recall | Precision per rule+file | Why |
|---|---|---|---|---|---|---|
| dtach 0.9 | autotools, QNX | 3 (2 / 3) | 1 | 0/1 | 0/2 | the one break is `forkpty` (QNX: `<unix.h>`); PS212 stayed silent because dtach's own fallback `forkpty()` (under `#ifndef HAVE_FORKPTY`) counted as a local definition; 2 `select` header warnings wrong |
| libevdev 1.13.3 | Meson, host (QNX configure failed) | 8 (0 / 8) | 137 | 2/137 | 2/9 | its own `include/linux/input.h` switches on `__linux__`/`__FreeBSD__` with no other branch, so on QNX nothing defines the input-event API (most of the 137); the scanner skipped that file as a bundled kernel header; `min`/`max` warnings wrong |
| libgpiod 2.1.3 | autotools, host | 89 (48 / 62) | 23 | not scored | not scored | verify bug: it compiled tests/ and bindings/ that configure leaves out; host gcc lacked their deps |
| libmodbus 3.1.11 | autotools, QNX | 12 (12 / 12) | 0 | n/a | 0/7 | builds for QNX as is; 7 header-hygiene warnings (`select`, `timeval`) all wrong |
| libuev 2.4.1 | autotools, QNX | 11 (0 / 8) | 50 | not scored | not scored | verify bug: compiled examples/ and test/, which `make all` never builds |
| microcom 2023.09.0 | autotools, QNX | 7 (6 / 6) | 8 | 1/8 | 1/6 | missed `-lsocket` (6 link errors) and `B230400`; `CRTSCTS` found |
| rtl_433 25.02 | CMake, QNX | 283 (265 / 283) | 58 | 13/58 | 1/11 | `-lsocket` found; missed `strdup`/`stat`/`M_PI_2` under strict `-std=c99`; 8 `timeval` warnings wrong |
| tinyproxy 1.11.2 | autotools, QNX | 32 (0 / 32) | 0 | n/a | 0/3 | verify bug: qcc rejected `-ansi` with no diagnostic, so 0 errors were seen |
| **Pooled, 6 scored** | | | **204** | **7.8% (16/204)** | **10.5% (4/38)** | per finding 13.6% (6/44) |

The in-sample projects, re-scored with the same strict rules (`results/verify-*.txt`). These are
**in-sample**: rules PS222-PS226 and PS613 were written from their misses, so they flatter the tool.

| Project | Units (qcc ok / host ok) | QNX-only errors | Recall | Root-cause recall | Precision per rule+file | Per finding |
|---|---|---|---|---|---|---|
| can-utils `834ceef` (CMake, QNX) | 55 (0 / 55) | 179 | 41.3% (74/179) | 43.4% (36/83) | 73.5% (61/83) | 82.6% (152/184) |
| mavlink-router `5e38c7a` (Meson, host) | 21 (5 / 18) | 115 | 32.2% (37/115) | 33.3% (19/57) | 100% (15/15) | 95.0% (38/40) |
| mosquitto `766fa2c` (CMake, QNX) | 103 (103 / 103) | 0 | n/a | n/a | 0/2 | 0/2 |
| nng `caf6f9f` (CMake, QNX) | 92 (91 / 90) | 1 | 1/1 | 1/1 | 1/1 | 1/1 |
| tio `6fb3a64` (no usable configure) | 18 (1 / 1) | 15 | not scored | | | |
| **Pooled, 4 scored** | | **295** | **38.0% (112/295)** | **39.7% (56/141)** | **76.2% (77/101)** | 84.1% (191/227) |

Precision is per (rule, file) group, strict matching (same symbol, same line, or the exact
`#include` line), with run-time-only rules and likely-optional findings left out. A project is
not scored when host gcc compiles fewer than 80% of its units. Earlier, looser numbers (41.0%
precision, 36.0% recall on three projects, with ±2-line matching and run-time rules counted) are
in git history and are superseded by these.

What this says, plainly: on projects the rules were written from, shimyard points at the right
lines most of the time. On eight it had never seen, it found 8% of what qcc rejects, and most of
its warnings there were wrong. What changed after that, and a second fresh set, follow.

**Out of sample again: verify set 2, run once.** After run 3, set 1 became development data:
verify bugs were fixed and rules PS227, PS228 and PS614 were added from its misses and from the
port below (every rule re-checked by the SDK audit: 94 rules, 0 contradicted). Then eight new
projects were chosen and committed in `eval/verify-set-2.md` before anything ran on them, and
verify ran once (`results/verify-set-2/run1/`, scanner `a6b4cef`).

| Project | Build | Units (qcc ok / host ok) | QNX-only errors | Recall | Precision per rule+file | What happened |
|---|---|---|---|---|---|---|
| libserialport 0.1.2 | autotools, QNX | 2 (0 / 2) | 24 | 11/24 | 2/2 | CRTSCTS and the strict-ISO cause found; missed `B230400` built by `B##n` token pasting, `PATH_MAX`, `LOCK_EX` |
| socat 1.8.0.3 | autotools, QNX | 75 (72 / 74) | 5 | 2/5 | 1/7 | `-lregex` found; missed `FLUSHO`; 6 `select`/`timeval` header warnings wrong |
| lldpd 1.0.19 | autotools, host (`unsupported OS nto-qnx`) | 90 (8 / 90) | 88 | 16/88 | 4/10 | epoll/eventfd/timerfd found; 61 of the 88 are a verify artefact new in this run (errors outside the tree recorded as "compiler driver" errors, fixed after the run); without them 16/27 |
| ethtool 6.11 | per file (configure needs libmnl on both) | 77 (2 / 0) | 2613 | not scored | not scored | host gcc compiled 0 units |
| paho.mqtt.c 1.3.14 | CMake, QNX | 28 (14 / 28) | 10 | 7/10 | 1/1 | `-lsocket` found; missed `htobe32`/`be32toh` |
| nanomsg 1.2.1 | CMake, QNX | 98 (98 / 98) | 0 | n/a | 0/1 | builds for QNX as is; one wrong `-lsocket` warning |
| libmpdclient 2.22 | Meson, QNX | 57 (42 / 57) | 18 | 18/18 | 2/4 | PS227: strict `c_std=c99` + `_GNU_SOURCE`, which QNX ignores; `-lsocket` found |
| iputils 20240905 | per file (`resolv` missing on QNX, Meson failed on host too) | 9 (1 / 5) | 190 | not scored | not scored | host gcc compiled 5 of 9 |
| **Pooled, 6 scored** | | | **145** | **37.2% (54/145)** | **40.0% (10/25)** | per finding 88.2% (135/153) |

Next to run 3 on set 1 (7.8% recall, 10.5% precision), that is better out of sample, and still
modest. Two cautions. PS227, PS603 and PS614 are build-setting rules: verify credits them with every
QNX-only error of the kind they predict anywhere in the project (`verify_errors` in the catalogue),
so they lift recall in bulk. Counting only findings tied to the error's own line, symbol or
`#include`, set 2's recall is 20.0% (29/145). And the precision is over 25 rule+file groups.

Set 1 itself, re-run after those changes (`results/verify-set/dev-rerun/`; development data now, so
in-sample): 8 of 8 scored, recall 49.2% (156/317; line-level 18.3%, 58/317), precision 71.4% per
rule+file (25/35). The gap between that and set 2 is the honest measure of how much tuning helps.


## Dev split: earlier scanners (moved from the README, unchanged)

Earlier scanners, on dev under the same metric (`eval/dev_round1_scanner.json` is the
first scanner, re-scored; commit ids refer to the development history):

| Scanner | Hunk recall | Issue recall, per-package mean | Precision (lower bound) | Flags in patched files | Walls recall / precision |
|---|---|---|---|---|---|
| first scanner (`52b0a57`) | 24.3% | 41.9% | 13.8% | 506 | 44.2% / 27.1% |
| second scanner, sealed run (`30ebb6c`) | 23.5% | 44.3% | 24.8% | 258 | 27.9% / 21.4% |
| after the SDK audit (`648cf83`) | 23.5% | 44.3% | 25.1% | 255 | 27.9% / 21.4% |

The SDK corrections (rules that claimed a header or function was missing when SDP 8.0 has it)
removed 97 findings (3 of them in patched files) and did not change recall
(`eval/dev_pre_sdk_audit.json` is the dev score just before them). The second scanner halves the noise for the same recall, but it finds fewer walls. Most of that loss is one
decision: `connect()`, `bind()`, `listen()` and `accept()` now only count towards "needs -lsocket"
in files that include a socket header, because `std::bind` and Qt's `connect()` were firing it on
code with no sockets. That removed 7 false socket walls and also 7 real ones (Qt modules, ROS 2,
ccache), whose socket calls sit in files that get the headers indirectly. Under the old
proximity-only metric the first scanner scored 24.8% hunk recall, which a one-line `#if` grep
matched; that comparison is why the metric changed.



## Set 3 table and notes, as first reported in the README

Set 3: six projects, scanner and scorer frozen at the pre-registration commit `cf83b6e`
and run from a worktree of it (`results/verify-set-3/run1/`).

| Project | Units (qcc ok / host ok) | QNX-only errors | **Recall per root cause** | Recall per error | Recall, line level only | Precision per rule+file |
|---|---|---|---|---|---|---|
| i2c-tools-4.4 | 11 (1 / 10) | 148 | 14.3% (4/28) | 14.2% (21/148) | 14.2% (21/148) | 100.0% (11/11) |
| iperf-3.17.1 | 26 (11 / 26) | 1 | 100.0% (1/1) | 100.0% (1/1) | 100.0% (1/1) | 25.0% (1/4) |
| libmnl-1.0.5 | 4 (0 / 4) | 3 | 50.0% (1/2) | 66.7% (2/3) | 66.7% (2/3) | 50.0% (1/2) |
| libnl-3.10.0 | 206 (0 / 202) | 192 | 28.9% (26/90) | 26.0% (50/192) | 26.0% (50/192) | 23.6% (62/263) |
| libubox `a396f38` | 42 (5 / 33) | 24 | not scored: host gcc compiled 33/42 | | | |
| mbusd `c91a1ed` | 11 (10 / 11) | 6 | 100.0% (2/2) | 100.0% (6/6) | 16.7% (1/6) | 100.0% (2/2) |
| **Pooled (scored projects)** | | 350 | 27.6% (34/123) | 22.9% (80/350) | 21.4% (75/350) | 27.3% (77/282) |

i2c-tools: the `linux/i2c.h`/`i2c-dev.h` headers are found (110 errors); missed are implicit
declarations of the project's own `i2c_smbus_*` wrappers that follow from them (verify guessed this
plain-Makefile project's include paths). libnl and libmnl fail QNX configure (`libpthread is
required`, `Linux only, dude!`); shimyard says nothing about either. The `asm/types.h`,
`linux/types.h` and `endian.h` causes are found; the six PS112 (netlink) findings in libmnl's
`socket.c` were not confirmed by any compile error. libnl's 263 groups are mostly PS111 findings in the
bundled `include/linux-private` headers, which no unit includes on QNX: precision suffers.
libubox is not scored (host gcc compiled 33 of 42 per-file units); its epoll and timerfd causes were
found. mbusd: `-lsocket` and CRTSCTS found, nothing missed.


## Set 1, re-scored (moved from the README)

Set 1, re-scored, pooled over its 6 scored projects: per root cause 2.8% (4/143), per
error 7.8% (16/204), line level 1.5% (3/204), precision per rule+file 10.3% (4/39)
(`results/verify-set/rescored-run3/TABLE.md`; rtl_433's 45 strict-ISO errors were missed because
PS227 did not exist yet).

