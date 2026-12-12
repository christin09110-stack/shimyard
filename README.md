# Shimyard

Linux software does not run on QNX 8.0 as it comes. It is built for Linux system calls, and some
of the calls it leans on hardest (epoll, eventfd, timerfd) are not in QNX at all. Shimyard gives a
Linux project two ways onto QNX 8.0:

1. **Port it.** `shimyard scan` lists every line QNX 8.0 will reject before anything is compiled,
   `shimyard shims` writes epoll, eventfd and timerfd as plain C the project compiles in (built on
   QNX's own `ionotify()` and pulses), and `shimyard verify` grades the advice against qcc.
2. **Run it as it is.** `shimx` ([`runtime/`](runtime/)) loads an unmodified x86_64 Linux program
   into an ordinary QNX process and carries out each of its system calls with QNX calls. No Linux VM, no
   rebuild, no change to QNX.

## Run it as it is: shimx

The same files that run on Linux, on QNX 8.0 x86_64 (every row has its log in `runtime/`):

| Linux program, unmodified | On QNX 8.0 under shimx |
| --- | --- |
| official static busybox 1.35 | shell, pipes, fork + exec, ls, cat, sort, find, sha256sum (`tests/milestones.out`) |
| CPython 3.12.16 (python-build-standalone) | threads, sockets, json, hashlib; a threaded HTTP server answered 200 of 200 requests from the host (`tests/http.out`) |
| official onnxruntime 1.32 wheel from PyPI + numpy + Pillow, YOLOX-nano | raw output tensors **bit-identical** to the same wheel on Linux (same SHA-256), 10.3 ms vs 10.1 ms per inference (`demos/onnx/`) |
| Alpine Linux 3.25 minirootfs, SHA-256 and OpenPGP signature checked | its own `/bin/sh`, `apk update` over HTTPS, `apk add jq curl nginx` (13 packages), jq and nginx run, curl fetches over HTTPS with status 200 (`demos/alpine/run.out`, `distro/`) |
| stock PyPI moderngl 5.13 on Ubuntu's Mesa 26 | renders on the host's NVIDIA RTX 5000 through virgl: 2.73 ms/frame vs 2.34 ms natively on the host, output within 1 of the host's on every byte; host GPU busy 54.5 s of the 54.7 s run (`gpu/`) |
| Ubuntu's `eglinfo` (Mesa 26.0.8) | `virgl (NVIDIA RTX 5000 Ada Generation Laptop GPU)`, OpenGL 4.2 core (`gpu/results/05-*`) |
| a Linux program starting another: vfork + execve + wait, 300 rounds | 1.12 ms, against 0.76 ms for a native QNX fork + exec + wait (`tests/process-start.out`) |

A Linux program under shimx is a plain QNX process, so QNX can hold it to a budget and a security
policy, which `shimctl` sets at spawn (`runtime/ctl/`):

| A 1 ms QNX control loop (FIFO 70) beside the ONNX detector, 20 s | missed periods | worst response |
| --- | ---: | ---: |
| detector asks for FIFO 99 on every CPU, no envelope | 18,972 of 20,000 | 5.9 s |
| same request, priority ceiling 63 + 50% CPU budget | **3 of 20,000** | **1097 us** |

With the budget on, the loop does as well as with no detector at all (4 missed, worst 1101 us), and
the detector still runs at about 50 frames a second. In a secure-mode image, each Linux app or
distro gets its own uid and secpol type: inside it, a Linux shell is refused when it tries to raise
its priority to FIFO 99, signal a system service, open the serial console or the raw disk, read
procnto's memory, or list another distro's root. As QNX root with no type, it could do all six.

How shimx works: each `syscall` instruction is found by an x86-64 length decoder (it agrees with
objdump on 638,560 instruction boundaries) and rewritten, either to a jump into a per-site stub
(about 0.4 us a call) or to a trap handled in a signal handler. The program owns its thread pointer
for real through QNX's `ThreadCtl(_NTO_TCTL_TLS_SET_TP)`; clock reads go through a vDSO that reads
the QNX system page (24 ns). epoll, eventfd and timerfd inside shimx are the same shims Shimyard
writes for ports. Details, costs and the QNX behaviours found on the way: `runtime/README.md`.

## Upstream: qnx-ports/epoll

Testing QNX's open-source epoll against Shimyard's checks turned up two bugs. Pull request
[qnx-ports/epoll#8](https://github.com/qnx-ports/epoll/pull/8), open for review, fixes both: a thread
blocked in `epoll_wait()` was not woken when an already-ready descriptor was added (3.001 s before,
0.051 s after), and closing an epoll descriptor left its armed entries on a shared list (a
use-after-free that crashed our check program in 10 of 10 runs, none after). Issues #2 to #7 on the
same repository describe these two and four more behaviours. The patches and their QNX 8.0 logs are
also in `results/qnx-ports-epoll/fixes/`.

## Port it: scan, shims, verify

Port diary, short version. QNX SDP 8.0 has no epoll, eventfd or timerfd; Shimyard writes them as
plain C the project compiles in, and says beforehand which lines QNX will reject. Its epoll arms
each descriptor once with `ionotify()` and sleeps on a per-set channel for pulses, so a wake-up
costs about 35 µs whether the set holds no idle descriptors or 256; a `poll()` loop pays 3.1 ms at
256. Every one of the 258 shim checks passes on a QNX 8.0 target. QNX's open-source epoll
(qnx-ports/epoll) is flat as well but about 10 µs slower per wake, and passes 53 of the 81 epoll
checks (`./reproduce.sh qnx-ports-epoll`). Then `verify` grades Shimyard's own advice against qcc,
every finding checked.

Every number here comes from one entry point: `./reproduce.sh wake-bench | checks |
qnx-ports-epoll | webserver | grade <dir> | tests`.

Three commands, one per stage of a port:

- `shimyard shims` writes the code a port needs: `sys/epoll.h` + `qnx_epoll.c` (epoll on
  `ionotify()` and pulses, real `EPOLLET` edges, `EPOLLONESHOT`; `--epoll-backend poll` writes the
  earlier `poll()` one), `sys/eventfd.h` + `qnx_eventfd.c`, a timerfd on a kernel timer that
  delivers pulses, and `qnx_compat.h`;
- `shimyard scan` lists, before any compile, every line QNX 8.0 will reject, with the fix and a
  QNX 8.0 documentation link; no QNX SDK needed;
- `shimyard verify` builds the project with qcc from QNX SDP 8.0 and grades every finding against
  what the compiler actually rejects: 62.5% of root causes found on the latest seven projects
  picked in advance, every finding checked by qcc.

The demo port is linyacool/WebServer, a C++11 HTTP server on epoll and eventfd: on QNX 8.0 it
served 299,987 requests in 10 s to 100 clients with 0 failed, and 257,095 with 0 failed on the
ionotify epoll, its event-loop threads asleep in RECEIVE on their channels. Shimyard also built mavlink-router
and microcom (`results/`).

Why these three calls: eight of QNX's own ports in qnx-ports/aports (`1e319b1`), among them
Python 3, Weston, Wayland, foot and libevent, link `-lepoll`, `-leventfd` or `-ltimerfd` from a
separate `qnx-fd-notify` package; the SDP 8.0 install Shimyard is built against has none of the
three. Shimyard writes them as source the project compiles in.

Shimyard was called portscout until 2026-12-10. Runs frozen before then print that name, and
`portscout` still works as a command.

## Platform (ports)

| | |
|---|---|
| QNX | QNX OS 8.0, QNX Software Development Platform 8.0 (`source ~/qnx800/qnxsdp-env.sh`) |
| Toolchain | `qcc -Vgcc_ntox86_64` (gcc 12.2.0), `ntox86_64-gcc/g++` for Meson and autotools; `gcc_ntoaarch64le` for aarch64 cross builds |
| Target run | x86_64 QEMU/KVM image from `mkqnximage` (1 GB, io-sock, devc-pty); aarch64le cross-built only |
| Host | Linux, Python 3.10+, tree-sitter; `scan` and `shims` need no SDK, `verify` needs the SDP |
| QNX APIs in the generated shims | `ionotify()` with `_NOTIFY_ACTION_POLLARM` / `_NOTIFY_ACTION_EDGEARM` / `_NOTIFY_ACTION_POLL`, `MsgRegisterEvent(..., _NTO_REGEVENT_ALLOW_ANY_SERVER)` + `SIGEV_MAKE_UPDATEABLE`, `MsgSendPulse`, `TimerTimeout(..., _NTO_TIMEOUT_RECEIVE, ...)`, `ChannelCreate(_NTO_CHF_PRIVATE)`, `ConnectAttach(..., _NTO_SIDE_CHANNEL, ...)`, `MsgReceivePulse`, `timer_create` + `SIGEV_PULSE_INIT(..., SIGEV_PULSE_PRIO_INHERIT, ...)`, `timer_getoverrun`, `timer_settime`/`timer_gettime`; `ppoll` in the poll backend (`src/shimyard/data/shims/qnx_epoll_ionotify.c`, `qnx_timerfd.c`, `qnx_epoll.c`, `qnx_eventfd.c`) |

## Quick start

```sh
python3 -m venv .venv && .venv/bin/pip install -e '.[dev]'
.venv/bin/shimyard scan ~/src/WebServer/WebServer                             # text report
.venv/bin/shimyard scan ~/src/WebServer/WebServer --format html -o report.html # also json, sarif
.venv/bin/shimyard scan ~/src/WebServer/WebServer --fail-on error             # CI gate (default: never)
.venv/bin/shimyard shims ~/src/WebServer/WebServer -o gen                     # compat header, shims, link lines
# with QNX SDP 8.0 (~/qnx800, $SHIMYARD_QNX_SDK, or a shell that sourced qnxsdp-env.sh):
.venv/bin/shimyard verify ~/src/mosquitto -o verify.json --html verify.html
```

From a clean checkout, one script clones linyacool/WebServer, writes its shims, builds it with the
SDP and load-tests it on a booted target: `results/port-webserver/reproduce.sh <workdir> <ssh port>`
(mavlink-router: `results/port-demo-3/reproduce.sh`). One load test per boot; reboot between runs: back-to-back WebBench runs can stall a 2-vCPU QEMU guest. `INSTALL.md` covers the tests, the
QEMU target and rebuilding the evaluation corpus; `docs/DEMO.md` is the three-minute demo.

## What a report looks like

linyacool/WebServer at `7e18602`, the server's 47 files, one line per rule (`shimyard scan`, 0.2 s;
full output in `results/port-webserver/1-scan.txt`):

```
47 files (42 C/C++, 5 build). 16 errors, 14 warnings, 0 notes, plus 6 likely optional (...); 10 rules with work to do.
ERROR   PS101 epoll is not part of QNX libc  [12 in 6 files, 16.0 pts, basis: corpus]
WARNING PS102 epoll features the qnx-ports library does not provide  [11 in 4 files, 6.0 pts, basis: corpus]
ERROR   PS103 eventfd has no QNX equivalent  [2 in 1 files, 5.5 pts, basis: doc]
ERROR   PS111 Linux kernel headers (linux/*, asm/*) do not exist on QNX  [1 in 1 files, 3.5 pts, basis: corpus]
ERROR   PS113 syscall() and SYS_* numbers are Linux ABI  [2 in 2 files, 3.0 pts, basis: corpus]
ERROR   PS107 prctl is Linux-only  [2 in 1 files, 2.5 pts, basis: knowledge]
... then bzero, librt, strict -std=c++11, no -lsocket
```

Each finding expands to its lines, the fix and a QNX 8.0 documentation link. Product code comes
first, then rules that fire only in tests and examples, then findings inside `HAVE_`/`WITH_`
feature tests, outside the counts. The report also says how many findings it suppressed and why:
code in branches QNX never compiles (`#ifdef __linux__`), code already in a QNX branch, feature
tests and the project's own fallbacks, bundled kernel headers, gnulib, generated tables.

## The rules

104 rules in `src/shimyard/rules/catalogue.yaml`: Linux kernel interfaces (epoll, eventfd, timerfd,
inotify, netlink, SocketCAN, `termios2`), glibc extensions, QNX libc differences (`SA_RESTART`,
`forkpty()` in `<unix.h>`, functions 8.0 removed), OS lists that leave QNX out, `/proc` and `/sys`
paths, real-time readiness (256 KB thread stacks, `nice()`, inherited scheduling, the priority
ability), build files (`-lsocket`, librt, `config.sub` too old for `aarch64le`) and QNX 7 to 8.0
migration (`InterruptAttach`, `ClockPeriod()`, `qtime->nsec`, io-pkt). Each rule names its source:
a qnx-ports patch (`corpus`), a QNX 8.0 documentation page (`doc`), the SDK itself (`sdk`), or
`knowledge`, which the output labels as not yet confirmed.

## The generated shims

For epoll, Shimyard writes `epoll_create1/ctl/wait/pwait` on QNX's own notification mechanism:
each set owns a private channel, `epoll_ctl` arms the descriptor once with
`ionotify(_NOTIFY_ACTION_POLLARM)` and the resource manager sends a pulse when it turns ready, so
idle descriptors cost nothing per wait. `EPOLLET` is a real edge (`_NOTIFY_ACTION_EDGEARM`),
`EPOLLONESHOT` is honoured, and `epoll_ctl` from another thread reaches a wait in progress. On
QNX 8.0 a wake-up costs 34.8 µs with no idle descriptors and 34.6 µs with 256; the `poll()` backend
(`--epoll-backend poll`, still generated on request) costs 31.1 µs and 3,259.9 µs, a hand-written
pipe-and-`poll()` loop 25.9 µs and 3,102.6 µs (`results/wake-bench/wake-bench-ionotify-on-qnx.log`).
For eventfd
it writes a 64-bit counter on a pipe: the pipe holds one byte while the counter is above zero, so
`poll()` and the epoll shim see it readable exactly when `read()` has a value (`EFD_SEMAPHORE`,
`EFD_NONBLOCK`, `eventfd_read/write`). For timerfd it writes a QNX kernel timer that delivers pulses
to one private channel per process; a thread in `MsgReceivePulse()` runs at each pulse's priority
and keeps a per-timer expiry count behind a pollable pipe, so `read()` returns the summed count as on
Linux (105 ms of a 10 ms timer reads 10). Link with `-Wl,--wrap=read,--wrap=write,--wrap=close`;
the three shims share one set of wraps. Design and the on-target checks
(`tools/shim_checks_on_qnx.sh`, 258 of 258 pass in ten programs, both epoll backends,
`results/shim-checks/ionotify-on-qnx.log`):
`docs/shims.md`.

## How accurate it is

Two yardsticks, both reported with their misses; method and every table in `eval/RESULTS.md`.

**QNX's own patches.** The qnx-ports/aports repository holds the patches QNX engineers wrote to port
each package. On the sealed half, scored once, shimyard finds about a third of the issues they
fixed, with twice the precision of the closest grep:

| Detector (sealed, 37 packages, 46 issues) | Issue recall, per-package mean | Precision (lower bound) |
|---|---|---|
| **shimyard** | 35.1% | 16.0% |
| grep: `#if` naming an OS | 23.9% | 7.9% |
| grep: every `#if` line | 54.1% | 2.9% |
| grep: catalogue names, no parsing | 14.0% | 1.8% |

**The QNX 8.0 compiler.** `verify` compiles each project with qcc and host gcc and groups QNX-only
errors by root cause. On seven projects written down before shimyard first ran on them
(`eval/verify-set-4.md`, run once, `results/verify-set-4/run1/`), shimyard explained 62.5% of the
root causes (50/80) and 93.8% of the findings the compiler could check were confirmed (106/113).
linuxptp carries 68 of those 80 causes; without it, 8 of 12. Averaged per project: 65.5%.

## Ports that run on QNX 8.0

- **linyacool/WebServer `7e18602`**, a C++11 HTTP server: an accept loop and four event-loop
  threads on epoll (`EPOLLET | EPOLLONESHOT`), woken by an eventfd. 13 changes: 3 generated by
  `shimyard shims` (epoll, eventfd, compat header), 2 build flags its findings asked for
  (`-lsocket`, `-D_QNX_SOURCE`), 5 hand edits at
  lines the scan named, following its fix text, and 3 the compiler found (`setbuffer`,
  `fwrite_unlocked`, `<rpc/types.h>`). Built with the repo's own Makefile and qcc. On the target,
  the repo's WebBench with 100 keep-alive clients for 10 s: 299,987 requests, 0 failed (recorded
  session), 344,721 and 0 failed in `results/port-webserver/4-target.log`, 353,521 and 0 failed
  after the epoll shim gained its cross-thread wake pipe (`6-target-wake-pipe.log`), and 355,770 and
  0 failed with the final poll-based shim (`7-target-gen-drain.log`). On the ionotify backend, fresh
  boots alternating with the poll backend on a rebuilt image: 255,561 and 257,095 requests against
  249,511 and 279,284, 0 failed in all four (`8-target-*.log`).
- **mavlink-router `5e38c7a`**, also built once the generated shims were in: 500 of 500 MAVLink
  frames routed UDP to UDP and 300 of 300 from a pty at 921,600 baud, all with good CRC; `pidin`
  shows the timer thread in RECEIVE. 12 of its 18 changes came from Shimyard
  (`results/port-demo-2/`, `-3/`).
- **microcom 2023.09.0**, a serial and RFC 2217 terminal: the generated compat header and four
  configure arguments, no source edits; `/dev/ttyp0` at 230,400 baud (`results/port-demo/`).

## Built against the SDK

- Every rule's claims (header missing, function not exported, macro present, needs `-lsocket`) are
  probed with qcc, the SDP headers and `ntox86_64-nm` over every SDK library (`tools/sdk_audit.py`):
  85 confirmed, 0 contradicted, 19 not checkable that way (`eval/sdk_audit.json`). The first audit
  found 14 of 85 rules wrong; they were corrected.
- The 1,931 names of the QNX 8.0 C Library Reference and the 111 io-sock functions are test data
  (`src/shimyard/data/qnx80_*.tsv`): a rule that calls a documented function missing, or suggests
  an undocumented one, fails the tests.
- The `#if` evaluator (`src/shimyard/ppeval.py`) knows `__QNX__` and `_NTO_VERSION` are 800 and that
  io-pkt is gone, so `#if __QNX__ >= 800` and `#ifdef __linux__` branches are classified as qcc would.
- Fix texts point at QNX APIs: `ThreadCtl(_NTO_TCTL_RUNMASK)`, `ionotify()`, `procmgr_ability()`,
  `InterruptAttachThread()`, `SYSPAGE_ENTRY(cpuinfo)`, `slog2f()`, `qcc -N`.
- 149 host tests (`pytest`); the SDK-dependent ones compile the generated header and shims with qcc
  as C and C++, and skip with a reason when the SDK is absent.

## What's next

- Rules for the three things the WebServer port found by compiling (`setbuffer`, the
  `*_unlocked` stdio calls, Sun RPC headers), with a qnx_compat.h mapping for the first two.
- mavlink-router re-run on the ionotify epoll, and an aarch64le target run of the ports (they
  already cross-build with `gcc_ntoaarch64le`, `results/port-demo-a64/`).
- A GitHub Action that posts the SARIF report on pull requests.

## Licence

Apache-2.0, Copyright (c) 2026 Shimyard. See `LICENSE` and `NOTICE`.
