#!/bin/bash
# Build shimyard's generated shims and their checks with qcc, run them on a QNX 8.0 target.
#
# usage: tools/shim_checks_on_qnx.sh <ssh port> [log file]
#   needs QNX SDP 8.0 (qnxsdp-env.sh sourced, or QNX_SDK pointing at it), a running target with
#   root SSH (key in $SHIMYARD_KEY). Exit status: 0 only if every check passed.
#
# What runs on the target:
#   epoll_test       data/shims/epoll_test.c + the ionotify backend (qnx_epoll_ionotify.c, generated
#                    as qnx_epoll.c by default), -Wl,--wrap=close -lsocket
#   eventfd_test     data/shims/eventfd_test.c + qnx_eventfd.c + the ionotify backend, -Wl,--wrap=read,--wrap=write,--wrap=close
#   eventfd_all      the same with qnx_timerfd.c linked too (its read/close wraps hand eventfds over)
#   epoll_test_poll, eventfd_test_poll   the same two on the poll() backend (--epoll-backend poll)
#   timerfd_wrap     data/shims/timerfd_test.c + qnx_timerfd.c, -Wl,--wrap=read,--wrap=close
#   timerfd_api      the same, unwrapped, through qnx_timerfd_read()/qnx_timerfd_close()
#   timerfd_cxx      the same as timerfd_wrap, test compiled as C++
#   multi_wrap/nowrap examples/timerfd_multi: two translation units, two threads, 400 timers
set -euo pipefail
port=${1:?ssh port}
log=${2:-}
root=$(cd "$(dirname "$0")/.." && pwd)
shims=$root/src/shimyard/data/shims
multi=$root/examples/timerfd_multi
if [ -z "${QNX_HOST:-}" ]; then
  # shellcheck disable=SC1091
  source "${QNX_SDK:-$HOME/qnx800}/qnxsdp-env.sh" > /dev/null
fi
out=$(mktemp -d)
trap 'rm -r "$out"' EXIT

# the generated epoll header is written as qnx_include/sys/epoll.h
mkdir -p "$out/inc/sys"
cp "$shims/qnx_epoll.h" "$out/inc/sys/epoll.h"
cp "$shims/qnx_eventfd.h" "$out/inc/sys/eventfd.h"
cc="qcc -Vgcc_ntox86_64 -O2 -Wall -Wextra -Werror"
wrap="-Wl,--wrap=read,--wrap=close"
ion=$shims/qnx_epoll_ionotify.c
$cc -I"$out/inc" "$shims/epoll_test.c" "$ion" -lsocket -Wl,--wrap=close -o "$out/epoll_test"
$cc -I"$out/inc" "$shims/eventfd_test.c" "$shims/qnx_eventfd.c" "$ion" -Wl,--wrap=read,--wrap=write,--wrap=close -o "$out/eventfd_test"
$cc -I"$out/inc" -I"$shims" "$shims/eventfd_test.c" "$shims/qnx_eventfd.c" "$ion" "$shims/qnx_timerfd.c" -Wl,--wrap=read,--wrap=write,--wrap=close -o "$out/eventfd_all"
$cc -I"$out/inc" "$shims/epoll_test.c" "$shims/qnx_epoll.c" -lsocket -Wl,--wrap=close -o "$out/epoll_test_poll"
$cc -I"$out/inc" "$shims/eventfd_test.c" "$shims/qnx_eventfd.c" "$shims/qnx_epoll.c" -Wl,--wrap=read,--wrap=write,--wrap=close -o "$out/eventfd_test_poll"
$cc -I"$shims" "$shims/timerfd_test.c" "$shims/qnx_timerfd.c" $wrap -o "$out/timerfd_wrap"
$cc -I"$shims" -DUSE_API "$shims/timerfd_test.c" "$shims/qnx_timerfd.c" -o "$out/timerfd_api"
$cc -c "$shims/qnx_timerfd.c" -o "$out/qnx_timerfd.o"
qcc -Vgcc_ntox86_64_cxx -O2 -Wall -Wextra -Werror -I"$shims" -x c++ -c "$shims/timerfd_test.c" -o "$out/t_cxx.o"
qcc -Vgcc_ntox86_64_cxx "$out/t_cxx.o" "$out/qnx_timerfd.o" $wrap -o "$out/timerfd_cxx"
$cc -I"$shims" "$multi/main.c" "$multi/arm.c" "$shims/qnx_timerfd.c" $wrap -o "$out/multi_wrap"
$cc -I"$shims" -DNOWRAP "$multi/main.c" "$multi/arm.c" "$shims/qnx_timerfd.c" -o "$out/multi_nowrap"

bins="epoll_test eventfd_test eventfd_all epoll_test_poll eventfd_test_poll timerfd_wrap timerfd_api timerfd_cxx multi_wrap multi_nowrap"
opts=(-i "${SHIMYARD_KEY:?set SHIMYARD_KEY to the target root key}" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
      -o LogLevel=ERROR)
# shellcheck disable=SC2086
(cd "$out" && scp -q -P "$port" "${opts[@]}" $bins root@127.0.0.1:/tmp/)
run() {
  echo "# $(date -u +%FT%TZ) qcc -Vgcc_ntox86_64 (gcc $(ntox86_64-gcc -dumpversion)) -O2 -Wall -Wextra -Werror, ssh port $port"
  ssh -p "$port" "${opts[@]}" root@127.0.0.1 "uname -a; rc=0
    for b in $bins; do echo \"== \$b\"; /tmp/\$b || rc=1; done
    echo \"== target exit \$rc\"; exit \$rc"
}
if [ -n "$log" ]; then run 2>&1 | tee "$log"; exit "${PIPESTATUS[0]}"; else run; fi
