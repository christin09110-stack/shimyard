# verify set 5 (chosen 2026-11-14, before any scan or verify run on them)

Why a fifth set: set 4's found causes were mostly missing headers (seen when the set 4 results were read),
which qcc reports in a second and the SDK file list predicts. This set is chosen for projects
expected to fail, if at all, on **semantics**: termios, signals, socket options, process and
fd handling. The reasons below are stated from what each program does, before looking at its
source. Scanner and scorer are frozen at the commit that adds this file; the run uses a worktree
of it, once per project, and the numbers go into the README as they come out.

Scoring rules: as set 4 (knock-on rule v2 in force; scored only if host gcc compiles >= 80% of
units; pooled counts over scored projects; per finding precision reported with the no-verdict
count).

Selection rules: as set 4 (C, small, real users; not in qnx-ports `aports` or `build-files/ports`
by name; no `__QNX__`/`__QNXNTO__` by grep; release tarballs with generated `configure` where
autotools; none of the projects already used). **picocom 3.1 was downloaded and dropped**: it is in
qnx-ports `build-files/ports` (checked via the GitHub API after download). All four below: 0 files
match the `__QNX__` grep; none in either qnx-ports list.

| Project | Version / source | Build | Why it should fail on semantics, not headers |
|---|---|---|---|
| lrzsz | 0.12.20 tarball, ohse.de (sha256 c28b36b1...) | autotools | ZMODEM over a serial line: raw termios setup, alarm()/SIGALRM timeouts, old BSD/SysV tty code paths |
| pv | 1.8.5 tarball, ivarch.com (d22948d0...) | autotools | pipe viewer: SIGWINCH/SIGTSTP/SIGCONT handling, TIOCGWINSZ, splice()/posix_fadvise fast paths, /proc fd inspection |
| thttpd | 2.29 tarball, acme.com (99c09f47...) | autotools (old) | small HTTP server: socket options, setsockopt/SO_REUSEADDR, sendfile/mmap paths, chroot, signals |
| mini_httpd | 1.30 tarball, acme.com (9c448180...) | Makefile (units per file) | small HTTP server: fork per connection, crypt(), getaddrinfo, socket options, signals |

Location: `qnx/_clones/verify-set-5/<name>` (tarballs in `dl/`). Configure arguments: none.
Command (from the frozen worktree): `tools/run_verify_set.sh ../_clones/verify-set-5
results/verify-set-5/run1 lrzsz-0.12.20 pv-1.8.5 thttpd-2.29 mini_httpd-1.30`.
