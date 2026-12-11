#!/bin/bash
# Run shimyard's epoll checks and wake benchmark against qnx-ports/epoll (github.com/qnx-ports/epoll,
# the open-source libepoll.so) on a QNX 8.0 target, next to shimyard's ionotify epoll.
#
# usage: tools/qnx_ports_epoll/run_on_qnx.sh <ssh port> [log file]
#   needs git, QNX SDP 8.0 (qnxsdp-env.sh, or QNX_SDK), a target with root SSH (key in $SHIMYARD_KEY).
#   Builds qnx-ports/epoll at a pinned commit with qcc the way build-files/ports/epoll does
#   (-fvisibility=hidden, -DSLOG2), links it as libepoll.so.1.
# What runs on the target:
#   epoll_test_qp   data/shims/epoll_test.c on libepoll.so.1 (+ compat.c, see inc/sys/epoll.h; a wait
#                   with timeout -1 is capped at 3 s so a missed wake-up fails instead of hanging)
#   wake_qp         tools/wake_bench.c -DPIPEWAKE on libepoll.so.1 (pipe wake, epoll_wait)
#   wake_ion_pipe   tools/wake_bench.c -DPIPEWAKE on shimyard's ionotify epoll
# eventfd and timerfd are not in qnx-ports/epoll, so their checks have nothing to run against.
set -euo pipefail
port=${1:?ssh port}
log=${2:-}
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
shims=$root/src/shimyard/data/shims
commit=aea4585
if [ -z "${QNX_HOST:-}" ]; then
  # shellcheck disable=SC1091
  source "${QNX_SDK:-$HOME/qnx800}/qnxsdp-env.sh" > /dev/null
fi
out=$(mktemp -d)
trap 'rm -r "$out"' EXIT
git clone -q https://github.com/qnx-ports/epoll.git "$out/src"
git -C "$out/src" checkout -q "$commit"
q="qcc -Vgcc_ntox86_64 -O2"
for f in epoll epoll-mgr; do
  $q -fPIC -fvisibility=hidden -DSLOG2 -I"$out/src" -I"$out/src/public" -c "$out/src/$f.c" -o "$out/$f.o"
done
$q -shared -Wl,-soname,libepoll.so.1 -Wl,--exclude-libs,ALL -Wl,--unresolved-symbols=report-all \
   "$out/epoll.o" "$out/epoll-mgr.o" -lslog2 -o "$out/libepoll.so.1"
inc="-I$here/inc -DQNX_PORTS_EPOLL_H=\"$out/src/public/sys/epoll.h\""
# each check_*() call in main() becomes "if (!skipped("check_x")) check_x();" (see compat.c)
sed -e 's|^#include "sys/epoll.h"$|#include "sys/epoll.h"\nint skipped(const char *name);|' \
    -e '/^int main(void)/,$ s|^\( *\)\(check_[a-z0-9_]*\)(\(.*\));$|\1if (!skipped("\2")) \2(\3);|' \
    "$shims/epoll_test.c" > "$out/epoll_test_split.c"
$q -w $inc -I"$shims" "$out/epoll_test_split.c" "$here/compat.c" "$out/libepoll.so.1" -lsocket -Wl,--wrap=epoll_wait -o "$out/epoll_test_qp"
$q $inc -DPIPEWAKE -DBACKEND='"qnx-ports"' "$root/tools/wake_bench.c" "$out/libepoll.so.1" -o "$out/wake_qp"
mkdir -p "$out/inc/sys"; cp "$shims/qnx_epoll.h" "$out/inc/sys/epoll.h"
$q -I"$out/inc" -DPIPEWAKE -DBACKEND='"ionotify"' "$root/tools/wake_bench.c" "$shims/qnx_epoll_ionotify.c" \
   -Wl,--wrap=close -o "$out/wake_ion_pipe"
opts=(-i "${SHIMYARD_KEY:?set SHIMYARD_KEY to the target root key}" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
      -o LogLevel=ERROR)
(cd "$out" && scp -q -P "$port" "${opts[@]}" libepoll.so.1 epoll_test_qp wake_qp wake_ion_pipe root@127.0.0.1:/tmp/)
run() {
  echo "# $(date -u +%FT%TZ) qnx-ports/epoll $commit, qcc -Vgcc_ntox86_64 (gcc $(ntox86_64-gcc -dumpversion)) -O2, ssh port $port"
  ssh -p "$port" "${opts[@]}" root@127.0.0.1 "uname -a; export LD_LIBRARY_PATH=/tmp
    skip=''; for i in 1 2 3 4 5 6 7 8 9 10; do
      echo \"== epoll_test_qp run \$i SKIP='\$skip'\"; SKIP=\"\$skip\" /tmp/epoll_test_qp > /tmp/qp.out 2>&1; rc=\$?; cat /tmp/qp.out
      echo \"== epoll_test_qp exit \$rc\"; [ \$rc -gt 1 ] || break
      g=\$(grep '\\[group\\]' /tmp/qp.out | tail -1 | sed 's/.*\\] //'); echo \"DIED \$g\"; skip=\"\$skip \$g\"
    done
    echo '== wake bench, pipe wake'
    for n in 0 16 64 256; do for r in 1 2 3; do /tmp/wake_qp \$n; /tmp/wake_ion_pipe \$n; done; done"
}
if [ -n "$log" ]; then run 2>&1 | tee "$log"; exit "${PIPESTATUS[0]}"; else run; fi
