# mavlink-router re-scan with the current scanner

`scan.txt`: current portscout on a clean clone of mavlink-router 5e38c7a (the commit ported in
`results/port-demo-2`). In-sample: PS236-PS238 were written from this port, so this shows what the
rules now cover on the project they came from, not out-of-sample skill.

The six changes that were manual at unreported places in `results/port-demo-2/CHANGES.md` (13-18):

| # | Change | Reported now? |
|---|---|---|
| 13 | `<sys/socket.h>`, `<netinet/in.h>` added to mainloop.cpp (glibc pulls them in indirectly) | No (no rule) |
| 14 | `bzero` -> `memset` | Yes, PS236: endpoint.cpp 7 uses, ulog.cpp 2 (plus examples/) |
| 15 | `FASYNC` -> `O_ASYNC` (endpoint.cpp, 2 uses) | Yes, PS237: one finding for the file at line 1633; the use at 1255 is counted as "1 more" in the message, not given its own line |
| 16 | `IPV6_ADD_MEMBERSHIP` -> `IPV6_JOIN_GROUP` | Yes, PS238 (endpoint.cpp:1159) |
| 17 | xtermios.cpp `c_cc` table size, `XCASE`/`ECHOPRT` | No |
| 18 | `%m` in printf formats (QNX prints it literally) | No (run-time difference, no rule) |

So 3 of the 6 are now reported, all through in-sample rules. Counting them, 15 of the 18 changes
are at places portscout reports or come from its shims (12 before: 7 findings, 4 shims, epoll
shim), and 3 are still found only by hand.

Scan totals: 49 errors, 5 warnings, 14 rules with work (was 37 / 6 / 11 at `4c0e49b`).

Re-check at c6c1698 (2026-11-15 20:30 UTC): the same scan on the same clean clone gives output identical
to scan.txt (49 errors, 5 warnings, 14 rules; PS236/PS237/PS238 each reported). Still 3 of 6, in-sample.
