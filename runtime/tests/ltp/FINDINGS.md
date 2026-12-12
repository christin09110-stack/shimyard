# LTP syscalls: cheap, high-count failure causes (for the core runtime)

From run 1 (shimx 625f2e5, LTP 20260930, 1,552 tests). Ranked by tests that would move per fix.
Counts come from `enosys.py` / `summarize.py --causes` over the run logs. Notes only; nothing patched in src.

Already fixed after run 1: System V IPC (0193b88: msgget/semget/shmget, about 35 tests).

## 1. Plain ENOSYS where a cheap mapping exists

| syscall (nr) | tests | failing tests (sample) | suggested fix |
|---|---|---|---|
| mknod (133) / mknodat (259), incl. mkfifo | 23 | mknod01-09, open06/11, fcntl07, dup05, fsync03, lseek02, select01, unlink05, linkat01, read03, write04, statx01 | S_IFIFO -> QNX `mkfifo()` (the `pipe` resmgr runs); S_IFREG -> `open(O_CREAT\|O_EXCL)`+close; S_IFCHR/S_IFBLK -> EPERM for non-root |
| preadv/pwritev (295/296), preadv2/pwritev2 (327/328) | 12 | preadv01(_64), pwritev01/02(_64), preadv201/202, pwritev201/202 | QNX `preadv`/`pwritev`; v2: offset -1 = readv/writev, flags 0 only, else EOPNOTSUPP |
| timer_create/settime/gettime/getoverrun/delete (222-226) | 10 | timer_create01-03, timer_settime01-03, timer_delete01, timer_getoverrun01, timer_gettime01, clock_settime03 | QNX `timer_create` with SIGEV_SIGNAL/SIGEV_NONE, delivered through the existing signal path (as alarm) |
| capget/capset (125/126) | 22 (CONF today) | capget01/02, capset01-04, bpf_prog02-07, landlock01.. | capget: version 0x20080522, euid 0 -> all bits in effective/permitted, else 0; capset: accept a subset of permitted, EPERM otherwise |
| xattr family (setxattr/lsetxattr/fsetxattr...) | 14 | getxattr01, listxattr01-03, lgetxattr01/02, llistxattr01-03, fgetxattr03, flistxattr01-03, removexattr01 | QNX has no xattrs: return **EOPNOTSUPP** instead of ENOSYS; LTP then reports TCONF, the Linux answer for a filesystem without xattrs |
| pidfd_open (434), pidfd_send_signal (424) | 10 | pidfd_open01-04, pidfd_getfd01/02, pidfd_send_signal01-03, ioctl_pidfd01 | pidfd_open: an fd remembered against the pid (poll readable on exit); send_signal -> kill |
| epoll_pwait2 (441) | 5 | epoll_pwait01-05 | epoll_pwait with a timespec timeout |
| chroot (161) | 5 | chroot01-04, realpath01 | shimx already prefixes the root (`-r`): chroot = replace the prefix for the process; EPERM non-root; errors from a stat of the path |
| setitimer/getitimer (38/36) | 3 | getitimer01, setitimer01/02 | ITIMER_REAL via the alarm path |
| sendmmsg/recvmmsg (307/299) | 3 | sendmmsg01/02, recvmmsg01 | loop over sendmsg/recvmsg |
| inotify_init/inotify_init1 (253/294) | 10 (CONF) | inotify01-12, inotify_init1_01/02 | only if the ionotify shim covers IN_MODIFY/IN_CREATE/IN_DELETE |

## 2. Wrong errno / behaviour (FAIL or BROK, not ENOSYS)

- Blocking waits interrupted by a signal: `pause()` returns EFAULT instead of EINTR (pause01). Same family hits
  the timeout: sigwaitinfo01, sigtimedwait01, rt_sigtimedwait01, kill11, nanosleep04, pselect02(_64),
  epoll_wait11/12, eventfd2_03, futex_wake03, clock_gettime01 (14 TIMEOUT). Guess: the EFAULT retry in
  dispatch.c (`commit_args` / sigsetjmp path) firing on an EINTR'd call.
- fcntl F_SETLEASE / F_GETLEASE -> EINVAL: 10 tests (fcntl23-27, 31, 32 and _64). Minimal lease: F_RDLCK if
  not open for write elsewhere, F_WRLCK if only this fd, F_UNLCK; F_GETLEASE returns the stored type.
  fcntl31 also wants F_GETOWN_EX/F_SETOWN_EX.
- fcntl F_GETPIPE_SZ / F_SETPIPE_SZ -> EINVAL: 5 tests (pipe12, pipe15, pipe2_04, splice02, vmsplice04).
  GETPIPE_SZ = 65536; SETPIPE_SZ: remember, round up to a page, EPERM above /proc/sys/fs/pipe-max-size.
- /proc gaps that TBROK in setup: /proc/cmdline (6 module tests), /proc/self/maps (epoll_pwait06, ioctl10),
  /proc/self/status without VmLck/VmPin (mlock201/203, munlockall01), /proc/sys/fs/pipe-max-size (fcntl30),
  /proc/sys/fs/lease-break-time (fcntl33).
- fcntl05: F_GETLK l_pid is the QNX pid, not the shimx-visible pid (2 tests).
- Two shimx segfaults: remap_file_pages01, sigaction02 (`shimx: [..] segmentation fault at rip=...`).

## 3. Environment, not runtime

- 169 tests TBROK "Failed to acquire device": they need a loop block device (`.needs_device`). No loop
  driver under QNX; on Linux this is CONFIG_BLK_DEV_LOOP.
- The Linux root had only 5 busybox names (`busybox cat echo ls sh`, mode 664). LTP shells out to `cp`, `id`,
  `mkfifo`, `losetup`...; hard-linking every busybox applet into /bin (and `/usr/bin`, `/usr/sbin`, `/sbin` ->
  bin) fixes `Failed to copy '/opt/ltp/testcases/bin/execve_child' to '.'` and similar. Worth doing in the
  core Linux root too.
- /boot/config-6.1.0-shimx must exist in the Linux root, or tests TBROK "Cannot parse kernel .config".
- 21 tests NOTRUN: binaries not built in the LTP install (close_range01/02, getrlimit03, ioctl02, mallinfo2_01,
  mount08, msgstress01, pipeio x8, prot_hsymlinks, dirtyc0w(_shmem), dirtypipe, signal06, uname04).
