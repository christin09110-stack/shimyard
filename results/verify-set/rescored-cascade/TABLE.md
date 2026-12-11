Re-scored with cascade rule committed at e0edcfe (src/portscout/verify_cascade.py), from the frozen JSON; findings, errors and credits unchanged, only causes recomputed. Original numbers stay in the source directory.

| Project | Units (qcc ok / host ok) | QNX-only errors | **Recall per root cause** | Recall per error | Recall, line level only | Precision per rule+file |
|---|---|---|---|---|---|---|
| dtach-0.9 | 3 (2 / 3) | 1 | 0.0% (0/1) | 0.0% (0/1) | 0.0% (0/1) | 0.0% (0/2) |
| libevdev-1.13.3 | 8 (0 / 8) | 137 | 1.5% (2/137) | 1.5% (2/137) | 1.5% (2/137) | 22.2% (2/9) |
| libgpiod-2.1.3 | 89 (48 / 62) | 23 | not scored: host gcc compiled 62/89 | | | |
| libmodbus-3.1.11 | 12 (12 / 12) | 0 | n/a (0/0) | n/a (0/0) | n/a (0/0) | 0.0% (0/7) |
| libuev-2.4.1 | 11 (0 / 8) | 50 | not scored: host gcc compiled 8/11 | | | |
| microcom-2023.09.0 | 7 (6 / 6) | 8 | 33.3% (1/3) | 12.5% (1/8) | 12.5% (1/8) | 20.0% (1/5) |
| rtl_433 `5cae16f` | 283 (265 / 283) | 58 | 50.0% (1/2) | 22.4% (13/58) | 0.0% (0/58) | 9.1% (1/11) |
| tinyproxy-1.11.2 | 32 (0 / 32) | 0 | n/a (0/0) | n/a (0/0) | n/a (0/0) | 0.0% (0/5) |
| **Pooled (scored projects)** | | 204 | 2.8% (4/143) | 7.8% (16/204) | 1.5% (3/204) | 10.3% (4/39) |
