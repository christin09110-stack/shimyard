Re-scored with cascade rule committed at e0edcfe (src/portscout/verify_cascade.py), from the frozen JSON; findings, errors and credits unchanged, only causes recomputed. Original numbers stay in the source directory.

| Project | Units (qcc ok / host ok) | QNX-only errors | **Recall per root cause** | Recall per error | Recall, line level only | Precision per rule+file |
|---|---|---|---|---|---|---|
| ethtool-6.11 | 77 (2 / 0) | 2613 | not scored: host gcc compiled 0/77 | | | |
| iputils `10b5078` | 9 (1 / 5) | 190 | not scored: host gcc compiled 5/9 | | | |
| libmpdclient-2.22 | 57 (42 / 57) | 18 | 100.0% (2/2) | 100.0% (18/18) | 0.0% (0/18) | 50.0% (2/4) |
| libserialport-0.1.2 | 2 (0 / 2) | 24 | 50.0% (2/4) | 91.7% (22/24) | 4.2% (1/24) | 100.0% (2/2) |
| lldpd-1.0.19 | 90 (8 / 90) | 88 | 7.0% (5/71) | 18.2% (16/88) | 18.2% (16/88) | 36.4% (4/11) |
| nanomsg `fc3f684` | 98 (98 / 98) | 0 | n/a (0/0) | n/a (0/0) | n/a (0/0) | 0.0% (0/1) |
| paho.mqtt.c `2150ba2` | 28 (14 / 28) | 10 | 25.0% (1/4) | 70.0% (7/10) | 0.0% (0/10) | 100.0% (1/1) |
| socat-1.8.0.3 | 75 (72 / 74) | 5 | 25.0% (1/4) | 40.0% (2/5) | 20.0% (1/5) | 14.3% (1/7) |
| **Pooled (scored projects)** | | 145 | 12.9% (11/85) | 44.8% (65/145) | 12.4% (18/145) | 38.5% (10/26) |
| **Pooled, without the verify-artefact driver errors** | | 84 | 45.8% (11/24) | 77.4% (65/84) | 21.4% (18/84) | 38.5% (10/26) |
