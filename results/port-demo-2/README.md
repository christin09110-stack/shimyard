# Port demo 2: mavlink-router on QNX 8.0 (x86_64 QEMU)

A harder port than microcom: mavlink-router's event loop is epoll + timerfd, and its UART code is the
Linux termios2 ABI. CAN (can-utils) was not chosen: the QNX 8.0 QEMU image has no CAN device.

What was done (all on a clean checkout of `5e38c7a`, portscout `4c0e49b`):
1. `portscout scan` and `portscout shims` -> `1-scan.txt`, `2-shims.txt`, `shims/`.
2. Built with the SDK's gcc driver (`ntox86_64-g++`) through Meson (`qnx-port.cross`): unmodified it stops at
   configure on `find_library('rt')` (PS613, predicted); with portscout's shims and no source edits it stops on
   `asm/termbits.h`, `asm/ioctls.h` (PS111, predicted) and xtermios.cpp (not predicted); the final build links
   (`3-build-3-final.log`; needs libsocket, libc++, libm, libc, libgcc_s).
3. Every change is listed in `CHANGES.md`: 18 changes, 11 from findings or generated shims, 1 hand-written
   epoll-on-poll shim at the lines portscout reported, 6 manual fixes at places portscout did not report.
4. Ran on the QNX 8.0 target (`run-on-target.sh`, `target/mavtest.c` packs real MAVLink v2 HEARTBEATs with the
   project's own mavlink C library; log `4-run-on-qnx.log`):
   - UDP -> UDP: 500 HEARTBEATs sent to the router's UDP server, 500 received on the client endpoint, CRC good.
   - UART -> UDP: router on the devc-pty slave `/dev/ttyp0` at 921600 baud (`tcgetattr` reads back 921600 in and
     out); 300 HEARTBEATs written into `/dev/ptyp0`, 300 received over UDP.
   - The `-r` statistics print once a second: that is a timerfd from `qnx_timerfd.c` (a kernel timer with a pulse,
     received by the shim's thread, visible in `pidin` as a second thread in RECEIVE).
   - timerfd shim tests (two files, two threads, plain close()): `timerfd-shim-on-qnx.log`.

Rebuild: `source ~/qnx800/qnxsdp-env.sh`; compile `shims/qnx_timerfd.c` and `manual-files/qnx_epoll.c` with
`qcc -Vgcc_ntox86_64 -c` into the object paths `qnx-port.cross` names; apply `manual.patch` to the pristine clone;
`meson setup b3 mavlink-router --cross-file qnx-port.cross -Dsystemdsystemunitdir=no && ninja -C b3 src/mavlink-routerd`.
Then `./run-on-target.sh <ssh port> b3/src/mavlink-routerd <mavtest>`.

Not done / did not work: hardware flow control was not exercised (the CLI has no option; the code path compiles
to `qnx_serial_set_rtscts`); TCP endpoints and log endpoints not tested; examples/ and gtest programs not built;
only x86_64; on devc-pty the master must be opened before the slave (an early run got EBUSY on `/dev/ptyp0`).
