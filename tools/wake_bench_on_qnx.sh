#!/bin/bash
# Build tools/wake_bench.c three times with qcc (generated eventfd + epoll on the ionotify backend,
# the same on the poll() backend, and a hand-written pipe + poll() baseline) and run all three on a
# QNX 8.0 target at 0, 16, 64 and 256 idle descriptors.
#
# usage: tools/wake_bench_on_qnx.sh <ssh port> [log file]
#   needs QNX SDP 8.0 (qnxsdp-env.sh sourced, or QNX_SDK pointing at it) and a target with root
#   SSH (key in $SHIMYARD_KEY). Each build runs three times per size, alternating.
#   Output lines: "shim eventfd+epoll ionotify", "shim eventfd+epoll poll", "baseline pipe+poll".
set -euo pipefail
port=${1:?ssh port}
log=${2:-}
root=$(cd "$(dirname "$0")/.." && pwd)
shims=$root/src/shimyard/data/shims
if [ -z "${QNX_HOST:-}" ]; then
  # shellcheck disable=SC1091
  source "${QNX_SDK:-$HOME/qnx800}/qnxsdp-env.sh" > /dev/null
fi
out=$(mktemp -d)
trap 'rm -r "$out"' EXIT
mkdir -p "$out/inc/sys"
cp "$shims/qnx_epoll.h" "$out/inc/sys/epoll.h"
cp "$shims/qnx_eventfd.h" "$out/inc/sys/eventfd.h"
cc="qcc -Vgcc_ntox86_64 -O2 -Wall -Wextra -Werror"
$cc -I"$out/inc" -DBACKEND='"ionotify"' "$root/tools/wake_bench.c" "$shims/qnx_eventfd.c" "$shims/qnx_epoll_ionotify.c" \
    -Wl,--wrap=read,--wrap=write,--wrap=close -o "$out/wake_ion"
$cc -I"$out/inc" -DBACKEND='"poll"' "$root/tools/wake_bench.c" "$shims/qnx_eventfd.c" "$shims/qnx_epoll.c" \
    -Wl,--wrap=read,--wrap=write,--wrap=close -o "$out/wake_shim"
$cc -DBASELINE "$root/tools/wake_bench.c" -o "$out/wake_base"
opts=(-i "${SHIMYARD_KEY:?set SHIMYARD_KEY to the target root key}" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
      -o LogLevel=ERROR)
(cd "$out" && scp -q -P "$port" "${opts[@]}" wake_ion wake_shim wake_base root@127.0.0.1:/tmp/)
run() {
  echo "# $(date -u +%FT%TZ) qcc -Vgcc_ntox86_64 (gcc $(ntox86_64-gcc -dumpversion)) -O2, ssh port $port"
  ssh -p "$port" "${opts[@]}" root@127.0.0.1 "uname -a
    for n in 0 16 64 256; do for r in 1 2 3; do /tmp/wake_ion \$n; /tmp/wake_shim \$n; /tmp/wake_base \$n; done; done"
}
if [ -n "$log" ]; then run 2>&1 | tee "$log"; exit "${PIPESTATUS[0]}"; else run; fi
