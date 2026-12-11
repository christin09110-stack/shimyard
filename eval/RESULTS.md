# shimyard: evaluation and port records

The README gives the headline numbers; this file has the method, every table, and the two ports in
full. Everything here comes from files in `eval/` and `results/`, and `INSTALL.md` has the commands
that regenerate them.

A note on provenance. Every out-of-sample set was written down before its run and the run used
the scanner exactly as it was at that point; in the development history each set file is committed
before its run. This repository is published as a single commit, so it cannot show that order
itself. What it keeps is the output of every run, frozen: findings, compiler errors and scores in
`results/verify-set*/run1/` and `eval/*.json`, from which `tools/rescore.py` recomputes the tables.
Commit ids quoted in `eval/*.md` refer to that development history; `eval/HISTORY.md` lists each one with its full id, date and the files it touched. The set files promise that
their numbers "go into the README"; the full tables now live here, and the README keeps the
headline.

## 1. Against QNX's own patches (qnx-ports/aports)

Scored against QNX's own work: the qnx-ports/aports repository (commit `1e319b1f`) holds the
patches QNX engineers wrote to port each package. The packages are split by a hash of their name
into a dev set (rules were written and tuned on it) and a sealed set (scored once, at the end).

A QNX hunk counts as found only if a finding is related to it: the finding's symbol, header or OS
macro appears in the hunk's lines and the finding is within 5 lines, or the hunk adds exactly the
fix the rule asks for (the header, or the library on the link line). An issue is one patch file
of one package; recall is averaged per package so that a few large patch sets do not dominate.
"Walls" are the shims and libraries each package's APKBUILD had to add (`-lepoll`, `-lsocket`,
`-lregex`, `-lfsnotify`, the locale and System V IPC shims). Precision is a lower bound, because a
finding that the port solved with a shim or a configure flag has no hunk to land on.

The same scorer runs three grep baselines: every `#if` line naming an OS macro, every `#if` line,
and every line that contains any name from shimyard's own catalogue (shimyard without parsing or
`#if` evaluation).

### Sealed split (scored once)

The sealed split was scored once, before the SDK audit corrected the rules, and it has not been
re-run since: running it again after changing rules would turn it into a second dev set. The
findings of that run are kept in `eval/heldout.json`.

37 packages with QNX hunks in scanned files, 260 hunks, 46 issues. `eval/heldout.json`.

| Detector | Hunk recall | Hunk recall, per-package mean | Issue recall, per-package mean | Precision (lower bound) | Flags in patched files |
|---|---|---|---|---|---|
| **shimyard** | 10.4% (27/260) | 21.7% | 35.1% (16/46 issues) | 16.0% | 243 |
| grep: `#if` naming an OS | 9.2% (24/260) | 12.3% | 23.9% (10/46 issues) | 7.9% | 381 |
| grep: every `#if` line | 25.4% (66/260) | 43.9% | 54.1% (23/46 issues) | 2.9% | 3426 |
| grep: catalogue names, no parsing | 4.2% (11/260) | 3.2% | 14.0% (7/46 issues) | 1.8% | 1416 |

Walls (shims and libraries the port needed, 20 in total): shimyard flags 30.0% of them with 28.6% precision; the catalogue-name grep flags 25.0% with 16.7%. Spearman correlation between shimyard's porting points and the size of the real patch: 0.366.

### Dev split (rules written and tuned here)

46 packages, 230 hunks, 72 issues. `eval/dev.json`, re-scored after the SDK audit and verify
corrections.

| Detector | Hunk recall | Hunk recall, per-package mean | Issue recall, per-package mean | Precision (lower bound) | Flags in patched files |
|---|---|---|---|---|---|
| **shimyard** | 23.5% (54/230) | 30.0% | 44.3% (28/72 issues) | 25.1% | 255 |
| grep: `#if` naming an OS | 17.8% (41/230) | 17.1% | 25.0% (16/72 issues) | 8.6% | 556 |
| grep: every `#if` line | 39.1% (90/230) | 44.4% | 59.2% (38/72 issues) | 4.5% | 2927 |
| grep: catalogue names, no parsing | 5.7% (13/230) | 5.8% | 13.6% (10/72 issues) | 2.0% | 1164 |

Walls (shims and libraries the port needed, 43 in total): shimyard flags 27.9% of them with 21.4% precision; the catalogue-name grep flags 14.0% with 12.0%. Spearman correlation between shimyard's porting points and the size of the real patch: 0.374.

Earlier scanners on the same dev metric, and why the metric changed, are in `eval/earlier-results.md`.

How to read this. On sealed data shimyard finds about a third of the issues QNX engineers
fixed, with twice the precision of the best grep that comes close in recall (the OS-macro grep),
and it is the better detector of the walls: the shims and libraries a port has to add. A grep for
every `#if` line finds more hunks, because QNX patches mostly edit `#if` chains, but 97% of what it
flags is unrelated, which makes it useless as a report. Hunk recall drops from dev to sealed
(23.5% to 10.4%) mostly because of one package: gdb carries 125 of the 260 sealed hunks, and
most of them update gdb's own QNX debugging-target code (`nto-procfs.c`, `nto-tdep.c`,
`i386-nto-tdep.c`), which no scanner of Linux constructs can be expected to find. Without gdb,
sealed hunk recall is 17.0% (23/135). The per-package means, which weight each package equally,
move much less (30.0% to 21.7% for hunks, 44.3% to 35.1% for issues).

What the metric cannot see:
- Many QNX hunks are not findable by reading the source: runtime workarounds (a `nl_langinfo`
  result, Vulkan retries), packaging (install directories, FetchContent) and policy choices
  (adding QNX to a feature list). A manual pass over the dev misses counted about 100 of 173
  missed dev hunks in those groups.
- Hunks in files shimyard does not scan (`.py`, `.sh`, test expectations) and in files missing
  from the fetched upstream tree are left out of the denominator.
- Every hunk of a patch whose file name contains "qnx" counts as a QNX hunk, so some packaging
  hunks are in the ground truth.
- These numbers measure agreement with QNX's patches. Agreement with the QNX 8.0 compiler is
  measured separately, in the next section.

## 2. Against the QNX 8.0 compiler (`shimyard verify`)

`shimyard verify <dir>` builds the compiler's view of a project and compares the scan with it:

1. It configures the project's own build system for QNX: CMake with a toolchain file modelled on
   the ones in qnx-ports/build-files (`set(QNX TRUE)`, qcc/q++, libraries and packages looked up in
   the SDK only), or Meson with a QNX cross file. If that configure fails, the failure is a
   finding of its own and the build system is configured for the host instead, only to learn
   include paths and generated headers. With neither, each file is compiled on its own.
2. It compiles every unit with `qcc -Vgcc_ntox86_64` and, with the same flags, with the host gcc.
   An error only qcc reports is a QNX difference. A missing header is recorded, replaced by an
   empty stub and the file compiled again, so the errors behind it surface too; errors about names
   the host's copy of that header provides are marked as cascades.
3. It collects the undefined symbols of the objects qcc produced and looks them up in the SDK's
   libraries: a symbol glibc has but QNX keeps in another library (`socket` in libsocket) is a
   link error, unless the configured build already links that library.
4. Every finding then becomes **confirmed** (a QNX-only error at its line or symbol, or at the
   `#include` line that leads to it), **not confirmed** (its file was compiled for QNX and nothing
   failed there), **not compiled**, or **not checkable** (paths, run-time and real-time behaviour,
   build-file rules). Missing third-party libraries (mysql, gmock) are listed apart and left out.

Recall is given three ways, and the first is the headline:
- **per root cause**: errors grouped by cause (`verify_score.cause_of`). Everything that recompiling
  with `-D_QNX_SOURCE` removes is one cause (strict ISO mode hides POSIX/BSD names on QNX); all
  link errors needing one library are one cause; a missing header and the errors that follow from
  it are one cause; anything else is its own. A cause counts as found if a finding explains any of it.
- **per error**: any credit, including the project-wide credit of a build-setting rule.
- **line level**: only errors a finding points at (same symbol, same line, or the `#include` line).

PS227 (strict ISO mode) is credited only with errors that verify saw disappear when it compiled the
failing unit again with `-D_QNX_SOURCE` (`verify_probe.py`). An earlier scorer credited it with every
implicit declaration in the project, which inflated per-error recall; it also called 20.0%
"line-level" while counting library-wide `-lsocket` credit; strictly it was 13.1%.

**Out of sample, pre-registered sets.** Each set was chosen and written down (`eval/verify-set*.md`)
before shimyard ran on it, run once with the scanner and scorer of that moment, and kept as
produced in `results/verify-set*/run1/`. Sets 1 and 2 were then used for development; the tables for
them below are **re-scored** with the current cause-level scorer: same frozen findings, same frozen
compiler errors, scan not re-run, rules unchanged (`tools/rescore.py`; every frozen error the probe
recompiled was reproduced). The numbers as first reported are in `eval/earlier-results.md`.

Set 4: seven projects pre-registered in `eval/verify-set-4.md`, scanner and scorer (with the
knock-on rule below) frozen at that point and run once (`results/verify-set-4/run1/`). This is the current out-of-sample number, and it is mostly one
project: linuxptp has 68 of the 80 root causes, and most found causes are missing headers.
Without linuxptp: per root cause 66.7% (8/12), per error 68.2% (45/66). Macro average over the 4
projects with causes: 65.5%. Precision **per finding** 93.8% (106/113; without linuxptp 15/16),
and 29 of 142 findings got no verdict (24 not checkable, 5 not compiled), counted in neither side.
The per rule+file figure in the table (98.2%) hides 6 unconfirmed linuxptp findings in `rtnl.c`.

| Project | Units (qcc ok / host ok) | QNX-only errors | **Recall per root cause** | Recall per error | Recall, line level only | Precision per rule+file |
|---|---|---|---|---|---|---|
| libite-2.6.1 | 34 (22 / 34) | 7 | 66.7% (4/6) | 57.1% (4/7) | 42.9% (3/7) | 100.0% (4/4) |
| linuxptp-4.4 | 71 (9 / 63) | 225 | 61.8% (42/68) | 36.0% (81/225) | 36.0% (81/225) | 100.0% (41/41) |
| mdnsd-0.12 | 11 (11 / 11) | 0 | n/a (0/0) | n/a (0/0) | n/a (0/0) | n/a (0/0) |
| memtester-4.7.1 | 3 (2 / 2) | 0 | not scored: host gcc compiled 2/3 | | | |
| netcalc-2.1.7 | 4 (4 / 4) | 0 | n/a (0/0) | n/a (0/0) | n/a (0/0) | n/a (0/0) |
| smcroute-2.5.7 | 18 (3 / 18) | 26 | 66.7% (2/3) | 34.6% (9/26) | 30.8% (8/26) | 90.0% (9/10) |
| ssdp-responder-2.0 | 7 (1 / 7) | 33 | 66.7% (2/3) | 97.0% (32/33) | 3.0% (1/33) | 100.0% (2/2) |
| **Pooled (scored projects)** | | 291 | 62.5% (50/80) | 43.3% (126/291) | 32.0% (93/291) | 98.2% (56/57) |

mdnsd and netcalc compile on QNX unchanged (no checkable finding either). Missed: 26 linuxptp
causes (`sys/timex.h`, PHC and hardware-timestamp structures, its `missing.h` fallbacks), libite's
`stdio_ext.h` and `MIN`, `_PATH_VARDB`, `v_spin`. The knock-on rule folded nothing in this set.

Set 5 (`eval/verify-set-5.md`, run once: `results/verify-set-5/run1/`)
was picked to fail on semantics, not headers. It measured almost nothing: 3 of 4 projects are not
scored (lrzsz and thttpd ship autoconf-2.13 scripts that reject verify's host/target arguments, on the host too; mini_httpd 3/4 host units),
and pv has one QNX-only error (`wcswidth` undeclared), which shimyard missed: 0/1. pv's 7 findings are runtime rules, not checkable by compiling.

**Knock-on rule** (`src/shimyard/verify_cascade.py`, written before set 4 was chosen):
an `implicit declaration` or `unknown type name` whose name is declared in a project header that
itself failed on a missing header joins that header's cause. Re-scored with it (frozen JSON,
causes only, `tools/rescore_cascade.py`, `results/verify-set*/rescored-cascade/`): set 3 cause
recall 33.3% (34/102) next to the original 27.6% (34/123) (i2c-tools 4/7 instead of 4/28); sets 1
and 2 pooled are unchanged (ethtool, unscored, loses 5 causes). The original tables stay below.

Set 3: six projects, scanner and scorer frozen before the run
(`results/verify-set-3/run1/TABLE.md`; per-project rows and notes in `eval/earlier-results.md`).
Pooled over the 5 scored projects: per root cause 27.6% (34/123), per error 22.9% (80/350), line
level 21.4% (75/350), precision per rule+file 27.3% (77/282). libubox not scored (host gcc 33/42).
Missed: i2c-tools' `i2c_smbus_*` implicit declarations (knock-ons, see above), libnl and libmnl's
configure checks (`libpthread is required`, `Linux only, dude!`); libnl's precision suffers from
PS111 findings in bundled `include/linux-private` headers.

Set 2, re-scored. lldpd's 61 "driver" errors are a verify artefact of
that run, fixed after it; the last row leaves them out.

Pooled: per root cause 12.9% (11/85), 45.8% (11/24) without the driver errors; per error 44.8%
(65/145); precision per rule+file 38.5% (10/26) (`results/verify-set-2/rescored/TABLE.md`).

Set 1, re-scored: per root cause 2.8% (4/143); details in `eval/earlier-results.md`.
What this says, plainly: on fresh projects shimyard explains between a quarter and two thirds
of the root causes qcc reports (62.5% on set 4; 33.3% on set 3 with the knock-on rule, 27.6%
without; 45.8% on set 2 without the artefact), and points at the exact line for a fifth to a third
of the errors. Precision per finding was 93.8% on set 4 (98.2% per rule+file) but 27-39% per rule+file on sets 2 and 3, where most
groups were PS111 findings in bundled Linux headers no unit includes, and header-hygiene warnings.
Five or so projects per set is a small sample; the spread between sets is the honest error bar. Misses found by set 2 became PS229-PS235, the
mavlink-router port added PS236-PS238; those help sets 1 and 2 only as development data.

The in-sample projects (can-utils, mavlink-router, mosquitto, nng, tio) are in `results/verify-*.txt`.

## 3. Port 1, microcom on QNX 8.0

microcom 2023.09.0 (a serial and RFC 2217 telnet terminal, from verify set 1) taken through
shimyard and run on the SDP 8.0 QEMU target (x86_64). Logs in `results/port-demo/`.

1. `shimyard scan` (`1-scan.txt`): CRTSCTS (PS224), `B230400` (PS228), no `-lsocket` (PS604),
   SocketCAN in `can.c` (PS111/PS121), `min`/`max` redefinitions (PS208, a note).
2. `shimyard shims` (`2-shims.txt`) writes `qnx_compat.h`: `CRTSCTS` as `IHFLOW | OHFLOW`, the
   high `Bxxx` names as plain numbers (QNX's `speed_t` is the rate itself), and the `-lsocket` line.
3. First build (`3-build-qnx.log`): configure `--host=x86_64-pc-nto-qnx8.0.0 --disable-can
   CFLAGS='-include qnx_compat.h' LIBS=-lsocket`. It compiled and then failed to link on
   `rpl_malloc`, which shimyard had not predicted: a cross configure assumes `malloc(0)` returns
   NULL. On the target, `malloc(0)` and `realloc(NULL, 0)` return non-NULL (`4-malloc0-on-qnx.log`),
   so that became rule PS614 (`5-scan-with-PS614.txt`): pass `ac_cv_func_malloc_0_nonnull=yes`.
4. Second build (`6-build-qnx.log`): links. No line of microcom's source was edited; the port is
   the compat header plus four configure arguments.
5. On the target (`7-run-on-qnx.log`): microcom on `/dev/ttyp0` at 230400 baud receives what the
   pty master sends, and `stty` reads back `baud=230400 ... -ihflow -ohflow`; in telnet mode it
   connects through io-sock to a server on the host and sends its RFC 2217 set-baud request
   (`ff fa 2c 01 00 01 c2 00`). It links `libedit.so.0` (QNX's readline) and `libsocket.so.4`.
6. `results/port-demo/reproduce.sh` repeats all of it from the tarball (`9-reproduce.log`):
   the build without the header stops on exactly `B230400` (serial.c:105) and `CRTSCTS`
   (serial.c:185), the build with it links, and the pty test passes again on the target.

## 4. Port 2, mavlink-router on QNX 8.0

mavlink-router (`5e38c7a`) routes MAVLink between flight controllers, companion computers and
ground stations. Its event loop is epoll plus timerfd and its UART code is the Linux `termios2`
ABI, so this port needs design changes, not only header fixes. can-utils was not chosen because the
QNX QEMU image has no CAN device. Everything is in `results/port-demo-2/` (`README.md`, `CHANGES.md`).

- Build (Meson cross file, SDK gcc driver): unmodified, configure stops on `find_library('rt')`
  (PS613, predicted). With the generated shims and no source edits it stops on `asm/termbits.h`
  and `asm/ioctls.h` (PS111, predicted). The final build links (`3-build-3-final.log`).
- The 18 changes, each attributed in `CHANGES.md`: 7 at the exact places findings named (PS613,
  PS111 x3, PS124 x2, PS205); 4 by generated shims alone (CRTSCTS, `getprogname()`, the timerfd
  shim with its link wraps, `-lsocket`); 1 epoll-on-`poll()` shim at the 7 lines PS101
  reported, first hand-written, now replaced by the one `shimyard shims` generates
  (`results/port-demo-3/`: rebuilt and re-run on the target, same results below); 6 manual at places shimyard did not report: `bzero`, `FASYNC`,
  `IPV6_ADD_MEMBERSHIP` (now PS236-PS238, so in-sample for this project), two socket headers glibc
  pulls in indirectly, the `c_cc` table size in `xtermios.cpp`, and `%m` in printf formats, which
  QNX prints literally (found at run time; no rule yet).
- On the target (`4-run-on-qnx.log`, `run-on-target.sh`, `target/mavtest.c` packs real MAVLink v2
  HEARTBEATs with the project's own C library): UDP to UDP, 500 sent, 500 routed, CRC good. UART
  to UDP: the router on the pty `/dev/ttyp0` at 921600 baud (`tcgetattr` reads back 921600), 300
  frames written into `/dev/ptyp0`, 300 routed over UDP. The once-a-second `-r` statistics come from
  the timerfd shim; `pidin` shows its pulse thread.
- Not tested: hardware flow control (no command-line option for it), TCP endpoints, the examples
  and gtest programs; x86_64 only.

The port links both generated shims with `-Wl,--wrap=read,--wrap=close` since the timerfd shim
returns Linux expiry counts; re-run on the target with the same results
(`results/port-demo-3/6-reproduce-timerfd-counts.log`). How the shims work: `docs/shims.md`.
