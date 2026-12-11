#!/bin/bash
# ./reproduce.sh <what> [ssh port]   one entry point for every number in the write-up.
#   wake-bench       wake-up cost at 0/16/64/256 idle descriptors, three builds (tools/wake_bench_on_qnx.sh)
#   checks           the shim checks, 10 programs (tools/shim_checks_on_qnx.sh)
#   qnx-ports-epoll  the same epoll checks and a pipe-wake bench on qnx-ports/epoll (tools/qnx_ports_epoll/)
#   webserver        linyacool/WebServer from its Git URL to a load test (results/port-webserver/reproduce.sh)
#   grade            shimyard verify on one project: ./reproduce.sh grade <project dir>
#   tests            the host tests (pytest)
# Target steps need QNX SDP 8.0 and a QNX 8.0 target with root SSH on 127.0.0.1:<ssh port>
# (default 2265, key in $SHIMYARD_KEY).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
what=${1:?what: wake-bench, checks, qnx-ports-epoll, webserver, grade, tests}
port=${2:-2265}
case "$what" in
  wake-bench)      exec "$here/tools/wake_bench_on_qnx.sh" "$port" ;;
  checks)          exec "$here/tools/shim_checks_on_qnx.sh" "$port" ;;
  qnx-ports-epoll) exec "$here/tools/qnx_ports_epoll/run_on_qnx.sh" "$port" ;;
  webserver)       exec "$here/results/port-webserver/reproduce.sh" "$(mktemp -d)" "$port" ;;
  grade)           exec shimyard verify "${2:?project dir}" --jobs 4 ;;
  tests)           cd "$here" && exec pytest -q ;;
  *) echo "unknown: $what" >&2; exit 2 ;;
esac
