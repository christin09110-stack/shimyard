Re-scored with cascade rule committed at e0edcfe (src/portscout/verify_cascade.py), from the frozen JSON; findings, errors and credits unchanged, only causes recomputed. Original numbers stay in the source directory.

| Project | Units (qcc ok / host ok) | QNX-only errors | **Recall per root cause** | Recall per error | Recall, line level only | Precision per rule+file |
|---|---|---|---|---|---|---|
| i2c-tools-4.4 | 11 (1 / 10) | 148 | 57.1% (4/7) | 14.2% (21/148) | 14.2% (21/148) | 100.0% (11/11) |
| iperf-3.17.1 | 26 (11 / 26) | 1 | 100.0% (1/1) | 100.0% (1/1) | 100.0% (1/1) | 25.0% (1/4) |
| libmnl-1.0.5 | 4 (0 / 4) | 3 | 50.0% (1/2) | 66.7% (2/3) | 66.7% (2/3) | 50.0% (1/2) |
| libnl-3.10.0 | 206 (0 / 202) | 192 | 28.9% (26/90) | 26.0% (50/192) | 26.0% (50/192) | 23.6% (62/263) |
| libubox `a396f38` | 42 (5 / 33) | 24 | not scored: host gcc compiled 33/42 | | | |
| mbusd `c91a1ed` | 11 (10 / 11) | 6 | 100.0% (2/2) | 100.0% (6/6) | 16.7% (1/6) | 100.0% (2/2) |
| **Pooled (scored projects)** | | 350 | 33.3% (34/102) | 22.9% (80/350) | 21.4% (75/350) | 27.3% (77/282) |
