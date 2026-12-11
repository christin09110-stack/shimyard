#!/bin/bash
# Reproduce the microcom port demo: fresh tarball -> portscout scan/shims -> QNX build -> run on target.
# usage: results/port-demo/reproduce.sh <microcom-2023.09.0.tar.xz> <ssh port> [work dir]
# Needs ~/qnx800 (SDP 8.0), a booted QNX 8.0 VM (see INSTALL.md) and its key in $PORTSCOUT_KEY.
set -e
tarball=${1:?microcom tarball}; port=${2:?ssh port}; work=${3:-$(mktemp -d)}
here=$(cd "$(dirname "$0")" && pwd); repo=$here/../..
source ~/qnx800/qnxsdp-env.sh >/dev/null
mkdir -p "$work" && cd "$work"
tar xf "$tarball"
src=$work/microcom-2023.09.0
"$repo/.venv/bin/portscout" scan "$src" > scan.txt
"$repo/.venv/bin/portscout" shims "$src" -o "$src"
mkdir -p build-plain build-qnx
echo "== without portscout's header (expected to fail on B230400 and CRTSCTS)"
(cd build-plain && "$src/configure" --host=x86_64-pc-nto-qnx8.0.0 CC=x86_64-pc-nto-qnx8.0.0-gcc --disable-can \
    LIBS=-lsocket ac_cv_func_malloc_0_nonnull=yes >/dev/null && make 2>&1 | grep -E "error:" | head -4) || true
echo "== with qnx_compat.h and the configure arguments the findings name"
cd build-qnx
"$src/configure" --host=x86_64-pc-nto-qnx8.0.0 CC=x86_64-pc-nto-qnx8.0.0-gcc --disable-can \
    CFLAGS="-O2 -include $src/qnx_compat.h" LIBS=-lsocket ac_cv_func_malloc_0_nonnull=yes >/dev/null
make >/dev/null 2>&1 && echo "microcom built: $(file -b microcom | cut -c1-60)"
opts=(-i "${PORTSCOUT_KEY:?set PORTSCOUT_KEY to the target root key}" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
scp -q -P "$port" "${opts[@]}" microcom "$here/pty2.sh" root@127.0.0.1:/tmp/
ssh -p "$port" "${opts[@]}" root@127.0.0.1 'uname -a; ldd /tmp/microcom; sh /tmp/pty2.sh'
