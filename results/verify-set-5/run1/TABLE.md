# verify set 5, run 1 (frozen worktree 3cd38b2)

| Project | Units (qcc ok / host ok) | QNX-only errors | Recall per root cause | Precision | Note |
|---|---|---|---|---|---|
| lrzsz-0.12.20 | 46 (14 / 16) | 14 | not scored | | autoconf 2.13 configure rejects host/target args (host too); host gcc 16/46 |
| pv-1.8.5 | 17 (16 / 17) | 1 | 0.0% (0/1) | n/a (7 findings, all not checkable) | missed: `wcswidth` implicit declaration, help.c:79 |
| thttpd-2.29 | 13 (8 / 8) | 1 | not scored | | autoconf 2.13, as lrzsz; host gcc 8/13 |
| mini_httpd-1.30 | 4 (3 / 3) | 2 | not scored | | no build system; host gcc 3/4 (75%) |
| **Pooled (scored)** | | 1 | 0.0% (0/1) | n/a | |
