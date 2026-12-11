#!/bin/bash
# Build the timerfd shim checks with qcc and run them on a QNX 8.0 target over SSH.
# usage: run-on-target.sh <ssh port> [out dir]   (needs ~/qnx800 and the VM key in $SHIMYARD_KEY)
set -e
port=${1:?ssh port}; out=${2:-$(mktemp -d)}
here=$(cd "$(dirname "$0")" && pwd); shims=$here/../../src/shimyard/data/shims
source ~/qnx800/qnxsdp-env.sh >/dev/null
mkdir -p "$out"
cc="qcc -Vgcc_ntox86_64 -Wall -Wextra -Werror -I$shims"
$cc "$here/main.c" "$here/arm.c" "$shims/qnx_timerfd.c" -Wl,--wrap=read,--wrap=close -o "$out/tfd_wrap"
$cc -DNOWRAP "$here/main.c" "$here/arm.c" "$shims/qnx_timerfd.c" -o "$out/tfd_nowrap"
cxx="qcc -Vgcc_ntox86_64_cxx -Wall -Wextra -Werror -I$shims -x c++"
$cxx -c "$here/main.c" -o "$out/main_cxx.o"; $cxx -c "$here/arm.c" -o "$out/arm_cxx.o"
$cc -c "$shims/qnx_timerfd.c" -o "$out/qnx_timerfd.o"
qcc -Vgcc_ntox86_64_cxx "$out/main_cxx.o" "$out/arm_cxx.o" "$out/qnx_timerfd.o" -Wl,--wrap=read,--wrap=close -o "$out/tfd_cxx"
opts=(-i "${SHIMYARD_KEY:?set SHIMYARD_KEY to the target root key}" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
scp -q -P "$port" "${opts[@]}" "$out/tfd_wrap" "$out/tfd_nowrap" "$out/tfd_cxx" root@127.0.0.1:/tmp/
ssh -p "$port" "${opts[@]}" root@127.0.0.1 'uname -a; rc=0
for b in tfd_wrap tfd_nowrap tfd_cxx; do echo "== $b"; /tmp/$b || rc=1; done; exit $rc'
