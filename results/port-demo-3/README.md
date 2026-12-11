# mavlink-router on QNX 8.0 with the generated epoll shim

Same port as `../port-demo-2` (same clone at `5e38c7a`, same `manual.patch`), with one change: the
hand-written `manual-files/qnx_include/sys/epoll.h` + `qnx_epoll.c` (change 6 in
`../port-demo-2/CHANGES.md`) are replaced by the files `portscout shims` writes for PS101:

    portscout shims mavlink-router -o qnx-gen/out     # writes qnx_include/sys/epoll.h, qnx_epoll.c, ...
    qcc -Vgcc_ntox86_64 -O2 -Iqnx-gen/inc -c qnx-gen/out/qnx_epoll.c -o qnx-gen/obj/qnx_epoll.o
    meson setup b4 mavlink-router --cross-file qnx-port-gen.cross -Dsystemdsystemunitdir=no
    ninja -C b4 src/mavlink-routerd

`qnx-gen/inc/sys/` holds the generated `epoll.h` and the timerfd forwarder from port-demo-2;
`compile_commands.json` of b4 has 0 references to the hand-written include dir, and `nm` shows
`epoll_pwait` (only the generated shim defines it). The generated `qnx_epoll.c` is byte-identical
to `src/portscout/data/shims/qnx_epoll.c`.

Run on the QNX 8.0 QEMU target (`../port-demo-2/run-on-target.sh 2236 b4/src/mavlink-routerd mavtest`,
log `4-run-on-qnx-generated-epoll.log`):
- UDP -> UDP: 500 HEARTBEATs sent, 500 parsed with good CRC, 0 dropped.
- UART (devc-pty `/dev/ttyp0`, 921600 in and out) -> UDP: 300 sent, 300 received, good CRC.
- `-r` statistics every second (timerfd shim), second thread in RECEIVE in `pidin`.

Effect on the attribution in `../port-demo-2/CHANGES.md`: change 6 (epoll, about 150 hand-written
lines) now comes from a generated shim, so 12 of 18 changes come from findings or generated shims
(was 11). The other 6 manual changes are unchanged by this run. Shim unit test on the same target:
`../epoll-shim/epoll-test-on-qnx.log` (21 checks pass). x86_64 only.

## One script (finish run, 2026-12-10)

`reproduce.sh [WORK] [SSH_PORT]` does all of the above from a clean checkout of this repo: clones
mavlink-router at `5e38c7a` from GitHub, scans the pristine tree, writes the shims, applies
`../port-demo-2/manual.patch`, compiles the shims with qcc, writes the Meson cross file, builds
`mavlink-routerd` and `mavtest`, and (with an SSH port) runs `../port-demo-2/run-on-target.sh`.
Run from a clean checkout on a freshly built `mkqnximage` x86_64 image: `5-reproduce-fresh-clone.log`
(compiler warnings from the mavlink headers filtered out; home directory shown as `~`):
UDP 500/500 with good CRC, pty 921600 300/300, pulse thread in RECEIVE.
