#!/bin/bash
# Port mavlink-router (5e38c7a) to QNX 8.0 with portscout, build it, and optionally run it on a
# QNX 8.0 QEMU target. Everything happens under WORK (default ./mr-port); nothing else is touched.
#
# usage: reproduce.sh [WORK] [SSH_PORT]
#   needs: a portscout install on PATH (or PORTSCOUT=...), QNX SDP 8.0 (qnxsdp-env.sh sourced, or
#   QNX_SDK pointing at it), meson, ninja, git. With SSH_PORT it also copies the build to a running
#   QEMU target (root SSH key in $PORTSCOUT_KEY), runs run-on-target.sh, then
#   tools/shim_checks_on_qnx.sh.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
pd2=$here/../port-demo-2
work=$(mkdir -p "${1:-mr-port}" && cd "${1:-mr-port}" && pwd)
port=${2:-}
portscout=${PORTSCOUT:-portscout}
if [ -z "${QNX_HOST:-}" ]; then
  # shellcheck disable=SC1091
  source "${QNX_SDK:-$HOME/qnx800}/qnxsdp-env.sh" > /dev/null
fi
bin=$QNX_HOST/usr/bin
step() { printf '\n== %s\n' "$*"; }

step "1. mavlink-router at 5e38c7a (with its mavlink C library submodule)"
if [ ! -d "$work/mavlink-router/.git" ]; then
  git clone -q https://github.com/mavlink-router/mavlink-router.git "$work/mavlink-router"
fi
git -C "$work/mavlink-router" checkout -q -f 5e38c7a   # pristine: drops an earlier run's patch
git -C "$work/mavlink-router" submodule update --init -q
git -C "$work/mavlink-router" log -1 --format='%h %s'

step "2. portscout scan (summary)"
"$portscout" scan "$work/mavlink-router" | sed -n '1,3p'

step "3. portscout shims -> $work/gen"
"$portscout" shims "$work/mavlink-router" -o "$work/gen"

step "4. the manual changes (results/port-demo-2/manual.patch, CHANGES.md lists all 18)"
(cd "$work" && patch -s -p1 -d mavlink-router < "$pd2/manual.patch")
git -C "$work/mavlink-router" diff --stat | tail -1
mkdir -p "$work/inc/sys" "$work/obj"
cp "$pd2/manual-files/qnx_port.h" "$work/inc/"
cp "$pd2/manual-files/qnx_include/sys/timerfd.h" "$work/inc/sys/"   # forwards to qnx_timerfd.h

step "5. compile the generated shims with qcc"
qcc -Vgcc_ntox86_64 -O2 -Wall -I"$work/gen" -c "$work/gen/qnx_timerfd.c" -o "$work/obj/qnx_timerfd.o"
qcc -Vgcc_ntox86_64 -O2 -Wall -I"$work/gen/qnx_include" -c "$work/gen/qnx_epoll.c" -o "$work/obj/qnx_epoll.o"
ls -l "$work/obj"

step "6. Meson cross build for x86_64 QNX 8.0"
inc="'-include', '$work/gen/qnx_compat.h', '-include', '$work/inc/qnx_port.h', '-I$work/gen', '-I$work/gen/qnx_include', '-I$work/inc'"
cat > "$work/qnx-x86_64.cross" <<EOF
[binaries]
c = '$bin/ntox86_64-gcc'
cpp = '$bin/ntox86_64-g++'
ar = '$bin/ntox86_64-ar'
strip = '$bin/ntox86_64-strip'
[host_machine]
system = 'qnx'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
[built-in options]
c_args = [$inc]
cpp_args = [$inc]
c_link_args = ['-lgcc_s']
cpp_link_args = ['-lgcc_s', '$work/obj/qnx_timerfd.o', '$work/obj/qnx_epoll.o', '-Wl,--wrap=read,--wrap=close', '-lsocket']
EOF
rm -rf "$work/build"
meson setup "$work/build" "$work/mavlink-router" --cross-file "$work/qnx-x86_64.cross" \
  -Dsystemdsystemunitdir=no > "$work/meson-setup.log"
tail -3 "$work/meson-setup.log"
ninja -C "$work/build" src/mavlink-routerd | tail -2
file "$work/build/src/mavlink-routerd"

step "7. mavtest (real MAVLink v2 HEARTBEATs, packed with the project's own C library)"
qcc -Vgcc_ntox86_64 -O2 -Wno-address-of-packed-member -I"$work/mavlink-router/modules/mavlink_c_library_v2" \
  "$pd2/target/mavtest.c" -o "$work/mavtest" -lsocket
file "$work/mavtest"

if [ -n "$port" ]; then
  step "8. run on the QNX 8.0 target (ssh port $port)"
  "$pd2/run-on-target.sh" "$port" "$work/build/src/mavlink-routerd" "$work/mavtest"

  step "9. the shims' own checks on the same target (tools/shim_checks_on_qnx.sh)"
  "$here/../../tools/shim_checks_on_qnx.sh" "$port"
fi
