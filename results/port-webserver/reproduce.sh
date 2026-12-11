#!/bin/bash
# linyacool/WebServer (C++11, epoll + eventfd, MIT) from its Git URL to a load test on QNX 8.0.
#
# usage: results/port-webserver/reproduce.sh <workdir> <ssh port>
#   needs: shimyard on PATH, QNX SDP 8.0 (qnxsdp-env.sh, or QNX_SDK pointing at it), a QNX 8.0
#   x86_64 target with root SSH on 127.0.0.1:<ssh port> (key in $SHIMYARD_KEY).
#   EPOLL_BACKEND=poll generates the poll() epoll backend instead of the default ionotify one.
# Writes 1-scan.txt, 2-shims.txt, 3-build.log and 4-target.log in <workdir>.
# One load test per boot; reboot between runs: back-to-back WebBench runs can stall a 2-vCPU QEMU guest.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
wd=${1:?workdir}; port=${2:?ssh port}
key=${SHIMYARD_KEY:?set SHIMYARD_KEY to the target root key}
commit=7e18602f15c5c64e006091aa03e04b927c255983
echo "reproduce.sh: one load test per boot; reboot the target between runs" >&2
if [ -z "${QNX_HOST:-}" ]; then
  # shellcheck disable=SC1091
  source "${QNX_SDK:-$HOME/qnx800}/qnxsdp-env.sh" > /dev/null
fi
mkdir -p "$wd"; cd "$wd"
[ -d WebServer ] || git clone -q https://github.com/linyacool/WebServer.git
git -C WebServer checkout -q "$commit"

# 1. what QNX 8.0 will reject, before any compile
shimyard scan WebServer/WebServer > 1-scan.txt
# 2. generated code: epoll and eventfd shims, compat header (server and load generator)
{ shimyard shims WebServer/WebServer -o gen --epoll-backend "${EPOLL_BACKEND:-ionotify}"
  shimyard shims WebServer/WebBench -o gen-bench; } > 2-shims.txt
# the edits shimyard did not generate (results/port-webserver/CHANGES.md)
git -C WebServer apply "$here/manual.patch"

# 3. cross-build with the SDP: the repo's own Makefile, flags from the findings
cc="qcc -Vgcc_ntox86_64 -O2"
{
  qcc -V 2>&1 | grep default
  $cc -Igen/qnx_include -c gen/qnx_epoll.c -o gen/qnx_epoll.o
  $cc -Igen/qnx_include -c gen/qnx_eventfd.c -o gen/qnx_eventfd.o
  make -C WebServer/WebServer -j4 WebServer CC="q++ -Vgcc_ntox86_64_cxx" CXX="q++ -Vgcc_ntox86_64_cxx" \
    CXXFLAGS="-std=c++11 -O2 -D_PTHREADS -D_QNX_SOURCE -I$PWD/gen/qnx_include -include $PWD/gen/qnx_compat.h" \
    LIBS="$PWD/gen/qnx_epoll.o $PWD/gen/qnx_eventfd.o -lsocket -Wl,--wrap=read,--wrap=write,--wrap=close"
  $cc -include gen-bench/qnx_compat.h WebServer/WebBench/webbench.c -lsocket -o webbench-qnx
  file WebServer/WebServer/WebServer webbench-qnx
} > 3-build.log 2>&1

# 4. on the target: the server with 4 event-loop threads, then the repo's own benchmark against it
opts=(-i "$key" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
ssh -p "$port" "${opts[@]}" root@127.0.0.1 'slay -f WebServer 2>/dev/null; rm -f /tmp/WebServer /tmp/webbench'   # an old copy blocks scp
scp -q -P "$port" "${opts[@]}" WebServer/WebServer/WebServer root@127.0.0.1:/tmp/WebServer
scp -q -P "$port" "${opts[@]}" webbench-qnx root@127.0.0.1:/tmp/webbench
ssh -p "$port" "${opts[@]}" root@127.0.0.1 'cd /tmp; uname -a; ldd ./WebServer
  rm -f ws.log
  nohup ./WebServer -t 4 -p 8080 -l /tmp/ws.log > /dev/null 2>&1 < /dev/null & sleep 1
  pidin -p WebServer -F "%a %b %h %p %J"
  curl -s -i -m 1 http://127.0.0.1:8080/hello; echo
  ./webbench -k -c 100 -t 10 http://127.0.0.1:8080/hello | tail -2
  slay WebServer > /dev/null; true' 2>&1 | tee 4-target.log
grep -q " 0 failed" 4-target.log
