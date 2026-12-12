# qnx-ports/epoll at aea4585: two fixes, checked on QNX 8.0

Two patches on github.com/qnx-ports/epoll `aea4585`, each run on the QNX 8.0 x86_64 guest under
QEMU (1 GB) on 2026-12-11 with the same 81 epoll checks as `../on-qnx.log`
(`tools/qnx_ports_epoll`: Linux values for the missing flags, `epoll_pwait` an ENOSYS stub,
waits with timeout -1 capped at 3 s, a crashing group skipped on the next run). Both fixes are open upstream for review as
https://github.com/qnx-ports/epoll/pull/8, with issues #2 to #7 on the same repository.

- `0001-Wake-waiters-when-EPOLL_CTL_ADD-or-EPOLL_CTL_MOD-fin.patch`: an ADD or MOD of a descriptor
  that is already ready wakes the waiters.
- `0001-Unlink-armed-entries-when-an-epoll-fd-is-closed.patch`: closing a set takes its entries off
  the shared armed list before freeing them.

`python3 tally.py checks-<build>.log`:

| build | pass | fail | never ran | crashed groups |
|---|---|---|---|---|
| base (`checks-base.log`) | 53 | 25 | 3 | check_cross_thread, check_many_waiters |
| + wake on ADD (`checks-wake.log`) | 54 | 24 | 3 | check_cross_thread, check_many_waiters |
| + close fix (`checks-close.log`) | 55 | 26 | 0 | none |
| both (`checks-combined.log`) | 56 | 25 | 0 | none |

`crash-rate.log`: the check program run 10 times in a row; base exits 139 (SIGSEGV) 10 of 10,
the close fix exits 1 (ran to the end, some checks failing) 10 of 10.

`repros-*.log`: six small repro programs per build; `03_add_ready` waits 3.001 s on the base build
and 0.051 s with the wake fix.
