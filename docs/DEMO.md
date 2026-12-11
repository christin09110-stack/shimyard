# shimyard: the 3-minute demo

The submission video follows `results/port-webserver/reproduce.sh` (linyacool/WebServer). This page is the
shorter microcom demo, with the commands and the files
each step shows. Everything shown is real output from this repository (`results/`); the QNX steps
run on the SDP 8.0 QEMU target set up as in `INSTALL.md`.

## 1. (0:00-0:15) The project

A Linux serial terminal, microcom 2023.09.0, that has never been built for QNX. Show the tarball
and its sha256 from `eval/verify-set.md`.

## 2. (0:15-0:50) What shimyard says

```sh
shimyard scan microcom-2023.09.0          # results/port-demo/5-scan-with-PS614.txt
shimyard shims microcom-2023.09.0 -o microcom-2023.09.0
```

Five findings, each with its QNX fact: `<termios.h>` stops at B115200 (PS228); CRTSCTS is
IHFLOW|OHFLOW on QNX (PS224); sockets live in libsocket (PS604); a cross configure's `rpl_malloc`
trap, with `malloc(0)` measured on the target (PS614); SocketCAN needs an io-sock module (PS111,
PS121). `shims` writes `qnx_compat.h`.

## 3. (0:50-1:20) The build

`results/port-demo/reproduce.sh` (log: `9-reproduce.log`). Without the header the build fails on
exactly the two lines shimyard named: `serial.c:105 'B230400' undeclared` and
`serial.c:185 'CRTSCTS' undeclared`. With the header and the four configure arguments the findings
give (`--disable-can`, `LIBS=-lsocket`, `ac_cv_func_malloc_0_nonnull=yes`, `-include
qnx_compat.h`) it links. `diff -r` against the tarball: no source line edited.

## 4. (1:20-2:10) On the QNX 8.0 target

- microcom on a pty (`/dev/ttyp0`) at 921600: at its prompt, `flow hard`; `stty -a < /dev/ttyp0`
  shows `+ihflow +ohflow baud=921600`, so the CRTSCTS mapping turns flow control on, not only
  compiles. (Our logged run, `7-run-on-qnx.log`, shows 230400 and the data path; the 921600 /
  `flow hard` readback was checked on a second, independently built VM. Do it live.)
- Telnet mode: microcom sends the RFC 2217 SET-BAUDRATE request over io-sock to a host server.
- The timerfd shim: `examples/timerfd_multi/run-on-target.sh`, then `pidin` showing the shim's
  single pulse thread; a timer made in one file and armed in another, 400 timers at once.
- If time allows, 10 seconds of the harder port: mavlink-router routing 300 MAVLink frames from the
  pty at 921600 to UDP (`results/port-demo-2/4-run-on-qnx.log`).

## 5. (2:10-2:45) verify

```sh
shimyard verify libserialport-0.1.2 -o v.json --html v.html   # re-scored view: results/verify-set-2/rescored/verify-libserialport.html
```

The qcc errors next to the findings that predicted them, grouped by root cause, misses in red.
Here: 21 of the 24 errors disappear when the unit is recompiled with `-D_QNX_SOURCE` (strict
`-std=c99` hides BSD/XSI names on QNX), so they are one cause, credited to PS227; CRTSCTS is found;
`B230400` built by `B##n` token pasting is missed.

## 6. (2:45-3:00) The honest numbers

Out of sample, pre-registered, run once, at root-cause level: set 4 (seven fresh projects) 62.5% of
root causes (50/80), 32.0% of errors at the exact line, precision per rule+file 98.2% (56/57). Show
the earlier sets beside it: set 3 27.6% (33.3% re-scored with the knock-on rule), set 2 45.8%
without the lldpd artefact, precision 27-39% on those two. Say what it does not catch: configure
checks such as libnl's `libpthread is required`, run-time differences such as `%m` in printf.

Do not show the old 100% verify headline or a per-error recall without the root-cause number
beside it.
