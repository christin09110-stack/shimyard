# The generated shims: epoll, eventfd and timerfd on QNX 8.0

`shimyard shims <dir>` copies these from `src/shimyard/data/shims/` when the scan fires PS104
(timerfd), PS103 (eventfd) or PS101/PS102 (epoll). All are plain C, need nothing outside libc, and
are linked with

    -Wl,--wrap=read,--wrap=write,--wrap=close     (write only when the eventfd shim is linked)

When several are linked, whichever `__wrap_read`/`__wrap_close` the linker keeps hands the call to the
others through weak references (`eventfd_all` below checks all three together).

The wraps are what make them behave like Linux; each section says what changes without them.

## timerfd (`qnx_timerfd.h`, `qnx_timerfd.c`)

QNX has no timerfd, but it has the pieces for one:

- one private channel per process (`ChannelCreate(_NTO_CHF_PRIVATE)`) and a side-channel connection
  to it (`ConnectAttach(..., _NTO_SIDE_CHANNEL, ...)`);
- per timer, `timer_create()` with `SIGEV_PULSE_INIT(..., SIGEV_PULSE_PRIO_INHERIT, code, slot|gen)`,
  so each expiry is a pulse that names its slot and carries the creating thread's priority;
- one detached thread in `MsgReceivePulse()` that runs at the priority of the pulse it handles;
- per timer, a pipe whose read end is the descriptor the program sees, so `poll()`, `select()` and
  the epoll shim work on it unchanged.

Expiry counting. The pulse thread adds each expiry (plus `timer_getoverrun()`) to the timer's
count and writes an 8-byte record into the pipe only if the pipe is empty. The pipe therefore never
holds more than one record, never fills, and never drops an expiry. The wrapped `read()` takes the
record and returns the whole count as one 8-byte value, as Linux does: after 105 ms of a 10 ms
periodic timer it returns 10 (`results/shim-checks/fix-r1-on-qnx.log`, the same check gives 10 on
Linux). `timerfd_settime()` forgets unread expiries, as on Linux. Builds that cannot add the wrap
call `qnx_timerfd_read()`; a plain unwrapped `read()` still gets correct totals, one wake-up later.

Closing. With the `close()` wrap the timer, its slot and the pipe's write end go at once. Without
it the pulse thread notices the closed reader (a zero-length `write()` gets EPIPE) at the next
expiry. A slot keeps its pipe's write end open, so the pipe's identity (`st_dev`/`st_ino`) cannot
be reused while the slot exists, and a reused descriptor number is never taken for a timer.
Descriptors below 4096 map straight to their slot; while no timer exists every wrapped `read()` and
`close()` costs one atomic load.

Stale pulses. Each slot has a generation number in the pulse value, bumped when the slot is freed,
so a pulse still queued for a closed timer is dropped instead of waking its successor.

## eventfd (`qnx_include/sys/eventfd.h`, `qnx_eventfd.c`)

The descriptor is the read end of a pipe; the 64-bit counter lives in a table in the process. Under
one lock the shim keeps exactly one byte in the pipe while the counter is above zero and none while
it is zero, so `poll()`, `select()` and the epoll shim see the descriptor readable exactly when a
`read()` would return a value. The wrapped `write()` adds to the counter (a 0 to non-zero step writes
the byte); the wrapped `read()` returns the counter and resets it, or with `EFD_SEMAPHORE` returns 1
and subtracts 1, and takes the byte when the counter reaches zero. A blocking read waits in `poll()`;
`EFD_NONBLOCK` gives EAGAIN. A write that would pass 2^64 - 2 blocks until a read, as on Linux.
`eventfd_read()`/`eventfd_write()` are provided. The counter is per process, so the descriptor is
not shared across `fork()`/`exec`.

## epoll (`qnx_include/sys/epoll.h`, `qnx_epoll.c`)

`qnx_epoll.c` has two backends, picked when the shims are written:

    shimyard shims <dir> -o gen                          # ionotify() and pulses (default)
    shimyard shims <dir> -o gen --epoll-backend poll     # poll(), the earlier backend

`qnx_epoll_backend()` returns `"ionotify"` or `"poll"`. Both pass the same checks on the target
(below); the edge-triggered ones run only on the ionotify backend.

### ionotify backend (default, `data/shims/qnx_epoll_ionotify.c`)

Each epoll set owns a private channel (`ChannelCreate(_NTO_CHF_PRIVATE)`) and a side-channel
connection to it, and registers one pulse with `MsgRegisterEvent(..., _NTO_REGEVENT_ALLOW_ANY_SERVER)`
made updateable (`SIGEV_MAKE_UPDATEABLE`): QNX 8.0 delivers only registered events and allows 256 per
process (`RLIMIT_SIGEVENT_NP`), and an updateable event keeps the value each arm passes, measured on the
target. `epoll_ctl(ADD)` arms the descriptor once with `ionotify(fd, _NOTIFY_ACTION_POLLARM, ...)`; the
pulse's value is the entry's slot and generation. When the descriptor turns ready its resource manager
(the pipe manager, io-sock, a `devc-*` driver) sends the pulse, and `epoll_wait()` wakes in
`MsgReceivePulse()`. An idle descriptor is never touched again, so a wait costs the same with 0 or 256
of them (measured below).

- **Ready list.** A pulse, or an ADD/MOD that finds the descriptor ready, lists the entry. A wait checks
  each listed entry: `poll(fd, 0)` for the exact `revents` (POLLHUP, POLLERR, POLLNVAL), and
  `ionotify()` again, which arms only when nothing is met. A level-triggered entry that was reported
  stays listed and is checked at the next wait, as Linux re-checks its ready list; one found idle is
  armed and leaves the list. Pulses already queued are taken before a wait with timeout 0, so a loop
  that only polls still sees them.
- **`EPOLLET`** uses `_NOTIFY_ACTION_EDGEARM`: reported once per change, then armed for the next one.
  `EPOLLOUT | EPOLLET` on a writable socket reports once and stays silent (the poll backend spins).
  ADD and MOD report the current level first, as Linux does. A manager without EDGEARM gets
  level-triggered delivery. `EPOLLET | EPOLLONESHOT` reports once per MOD either way, so it is armed
  like a level entry: one `ionotify()` per MOD and one `poll()` per event. QNX's pipe manager counts a change only when data arrives in an empty
  pipe, so a program has to drain to EAGAIN, which is what edge-triggered code does anyway.
- **`EPOLLONESHOT`**: disarmed after one report until `EPOLL_CTL_MOD`; a late pulse for it is dropped.
- **One notification per connection.** QNX keeps one `ionotify()` arm per connection: a second arm
  replaces the first, and a `poll()` on the descriptor cancels it (both measured). So the shim calls
  `poll()` only while the entry is not armed; a descriptor already watched by another set is armed
  through a private `dup()` (closed with the entry); and a program's own `poll()`/`select()` on a
  descriptor that is in a set must be followed by `qnx_epoll_rearm_fd(fd)`. The eventfd shim does that
  after a blocking read.
- **Threads.** Several threads waiting on one set receive from the same channel; a pulse wakes one.
  A thread that reports level-triggered entries while others wait sends one wake pulse, so the next
  waiter checks them too (Linux wakes the next waiter the same way): 16 waiters all see a readable pipe,
  and use 0.000 s of CPU after an ADD that leaves nothing to report. An edge-triggered change wakes one
  of four waiters. `epoll_ctl()` from another thread takes effect in a wait in progress: ADD or MOD of
  a ready descriptor sends a wake pulse, an idle one is armed and its own pulse comes later, DEL
  disarms it (`ionotify(..., _NOTIFY_ACTION_POLL, ..., NULL)`) and a queued pulse with an old
  generation is dropped.
- **Closing.** Link with `-Wl,--wrap=close`: `close()` drops the descriptor from every set (and closes
  any private dup). Without the wrap call `qnx_epoll_forget_fd(fd)` first: the resource manager drops
  the arm silently when the descriptor closes, so this backend cannot notice by itself.
- **`epoll_pwait`** installs the caller's mask around `MsgReceivePulse()`. A signal already pending
  that the mask unblocks ends the call with EINTR at once, and so does one sent during the wait. One
  that arrives in the few instructions between the mask swap and `MsgReceivePulse()` runs its handler
  without ending the wait: `MsgReceivePulse()` takes no mask, where `ppoll()` swaps it in the kernel.
- **Limits.** One channel per set, and a process has 100 (`RLIMIT_CHANNELS_NP`): `epoll_create1` says
  EMFILE past that. 65,536 descriptors per set. A descriptor whose manager has no notification
  (`/dev/null`, an epoll descriptor) is refused with EPERM.

### poll backend (`--epoll-backend poll`, `data/shims/qnx_epoll.c`)

Epoll on `poll()`: `epoll_create`/`epoll_create1`, `epoll_ctl` (ADD/MOD/DEL),
`epoll_wait`, and `epoll_pwait` on `ppoll()` so the signal mask is swapped atomically for the wait.
`EPOLLONESHOT` disarms until the next `EPOLL_CTL_MOD`. A wait rotates its starting entry so a busy
descriptor cannot starve the rest; the set's lock is released while `ppoll()` sleeps, so handlers in
other threads can call `epoll_ctl`. Each set has a wake pipe whose read end is in every wait, and a
successful `epoll_ctl` writes to it, so an ADD, a MOD re-arming an `EPOLLONESHOT` descriptor, or a DEL
made by another thread takes effect in a wait already in progress (even with timeout -1), as on Linux.
A wait woken only by such a change waits again for the time left; it never returns 0 early.
With several threads waiting on one set, each is woken once per change: the byte is drained as soon
as no wait in progress started before the change (a count of changes per set tells them apart), and
it is written under the set's lock, so the pipe never holds a byte nobody will drain. On QNX, 16
threads on one set use 0.000 s of CPU in the 500 ms after an ADD that leaves nothing to report
(0.248 s before this change).

- Closing a watched descriptor: the `close()` wrap drops it from every set, as Linux does (the
  timerfd shim's wrap calls the epoll one when both are linked). Without the wrap it drops out at the
  next wait, through POLLNVAL. Keying on the file instead of the number does not work on QNX 8.0,
  measured on the target: io-sock gives every UDP socket the same `st_ino`, and a new pipe gets the
  `st_ino` of the last one freed.
- `EPOLLRDHUP` is reported with a hang-up, and on a stream socket whose peer shut down its writing
  side (readable, and `recv(MSG_PEEK)` returns 0). `recv()` is in libsocket on QNX, so the shim refers
  to it weakly: programs with sockets link `-lsocket` and get it, others do not need the library.
- `EPOLLET` is accepted and delivered level-triggered. An edge-triggered loop reads or writes until
  EAGAIN, so it sees the same data. A descriptor registered for `EPOLLOUT | EPOLLET` without
  `EPOLLONESHOT` will spin, since a writable socket stays ready and every wait returns at once.
  `shimyard scan` warns about that mask (PS102). Pair it with `EPOLLONESHOT` and re-arm with
  `EPOLL_CTL_MOD`, or register `EPOLLOUT` only while output is queued. In linyacool/WebServer the
  scan flags `HttpData.cpp:313`, where the mask is set on a closing connection without an
  `epoll_ctl` call after it; no spin showed in the load tests on the target.
- The header makes `__uint32_t` visible, as glibc's `<sys/epoll.h>` does (through io-sock's
  `<sys/socket.h>` on QNX 8.0); Linux code declares event masks with it.
- Not supported: `EPOLLEXCLUSIVE` (rejected with EINVAL), an epoll descriptor inside another set. A wait is one `ppoll()` over the whole set, fine for a router, not for 10,000 sockets.

## Checks on the target

`tools/shim_checks_on_qnx.sh <ssh port> [log]` builds these with qcc and runs them on a QNX 8.0
target over SSH; it exits non-zero if any check fails.

| Binary | What it checks |
|---|---|
| `epoll_test` | add/mod/del, level and one-shot readiness, ADD/MOD/DEL from another thread during a wait with timeout -1, 16 threads waiting on one set going back to sleep after a change, `EPOLLET \| EPOLLONESHOT` re-armed by MOD and drained to EAGAIN, `epoll_pwait`'s mask with a pending signal and with one sent during the wait, a writer thread, closed descriptors, a reused descriptor number after `close()`, `EPOLLRDHUP` after `shutdown(SHUT_WR)`; one pipe in two sets (both see it, `close()` leaves no reader), 300 pipes in one set (past the 256 registered events), 300 sets opened and closed (100 channels), a DEL'd pipe's late readiness not reported for the slot's next entry, the program's own `poll()` then `qnx_epoll_rearm_fd()`, a loop that only waits with timeout 0. On the ionotify backend also: `EPOLLET` one event per change, `EPOLLOUT \| EPOLLET` on a writable socket not spinning, one edge waking one of four waiters |
| `epoll_test_poll` | the same on the poll backend, without the three edge-triggered checks |
| `eventfd_test` | counter sum and reset, EAGAIN at zero, short-read and 2^64-1 EINVAL, semaphore mode, a blocking read woken by another thread, epoll readiness, an eventfd in a set read by a blocking `read()` (its `poll()`) and still seen by the set afterwards, 4 threads x 25,000 writes summed exactly, `close()` frees it, plain pipes untouched by the wraps |
| `eventfd_test_poll` | the same, with the poll epoll backend |
| `eventfd_all` | the same with the timerfd shim linked too: its `read()`/`close()` wraps hand eventfds over |
| `timerfd_wrap`, `timerfd_cxx` | summed count (105 ms of 10 ms), EAGAIN and no readiness after the read, short-buffer EINVAL, re-arm forgets, blocking one-shot, a slow reader losing nothing over 2 s, plain pipes untouched by the wrap; as C and as C++ |
| `timerfd_api` | the same without wraps, through `qnx_timerfd_read()`/`qnx_timerfd_close()` |
| `multi_wrap`, `multi_nowrap` | `examples/timerfd_multi/`: two translation units, two threads creating 40 timers each, 300 create/arm/`close()` cycles, a reused descriptor number, 400 timers at once |

Last run: `results/shim-checks/ionotify-on-qnx.log` (258 checks in ten programs, all PASS, 0 FAIL;
fresh boot). The eight programs built as `shimyard shims` writes them by default, with the ionotify
backend, pass 166 checks: the 127 of the poll-era run plus 39 new ones; `epoll_test_poll` and
`eventfd_test_poll` pass 92 on the poll backend. Earlier runs: `results/port-webserver/shim-checks.log`
(127 in eight programs, poll backend) and `results/shim-checks/fix-r1-on-qnx.log` (76 in six). linyacool/WebServer
links the epoll and eventfd shims and serves a load test on the target
(`results/port-webserver/4-target.log`; with the ionotify backend `8-target-ionotify-1.log`,
`-2.log`); mavlink-router links epoll and timerfd
(`results/port-demo-3/6-reproduce-timerfd-counts.log`).

## What a wake-up costs on the target

`tools/wake_bench_on_qnx.sh <ssh port> [log]` builds `tools/wake_bench.c` three times with qcc: on
the generated eventfd and epoll with the ionotify backend, the same with the poll backend, and as the
pipe-and-`poll()` loop a hand port would write. Two threads ping-pong 20,000 times, each waiting on a
set that also holds 0, 16, 64 or 256 idle pipes (the same pipes in both sets, so the ionotify backend
arms the second set's through `dup()`); three runs per size, alternating. Last run on QNX 8.0
(QEMU/KVM, 2 vCPUs, fresh boot), `results/wake-bench/wake-bench-ionotify-on-qnx.log`, median of the
three run medians, round trip:

    idle   ionotify backend   poll backend   hand-written (pipe + poll)
       0        34.8 us          31.1 us              25.9 us
      16        35.0 us         128.6 us             124.7 us
      64        35.5 us         453.9 us             439.0 us
     256        34.6 us        3259.9 us            3102.6 us

The ionotify backend's cost does not move with idle descriptors: they are armed once, and a wake-up
is one pulse, one `poll(fd, 0)` and one `ionotify()` to re-arm. QNX's `poll()` arms every descriptor
with `ionotify()` on every call, so the poll backend and the hand-written loop grow together, to
about 3.1-3.3 ms at 256. With an empty set the ionotify backend costs 3.7 µs more than the poll
backend and 8.9 µs more than the hand-written loop; from 16 idle descriptors on it is the fastest,
and at 256 it is about 90 times faster than either.

The earlier two-way run (poll backend against the hand-written loop only) is
`results/wake-bench/wake-bench-on-qnx.log`: 28.0 / 117.7 / 431.0 / 3157.0 µs against 23.0 / 116.7 /
422.0 / 3165.5 µs.
