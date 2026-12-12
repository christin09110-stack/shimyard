#!/bin/bash
# Build gpu/build/shimx-gpu: shimx with the DRM module (shim/sys_gpu.c), without touching runtime/src.
# It snapshots runtime/src into gpu/build/src, adds the sys_gpu hook (one line in
# dispatch.c's group table + its prototype) and compiles exactly like runtime/build.sh.
set -e
G=$(cd "$(dirname "$0")" && pwd); RT=$(dirname "$G")
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null
B=$G/build; rm -rf $B/src-new; mkdir -p $B/src-new
# SRC_REV=<git rev>: build from that commit's runtime/src (reproducible); default: the working tree
if [ -n "$SRC_REV" ]; then (cd $RT && git archive "$SRC_REV" src | tar -x -C $B/src-new --strip-components=1); SRCDESC="runtime/src @ $SRC_REV"
else cp -a $RT/src/. $B/src-new/; SRCDESC="runtime/src @ $(cd $RT && git log -1 --format=%h -- src) + working tree"; fi
# core fixes found by the GPU work; skipped once runtime/src has them
for p in $G/patches/*.patch; do
  if patch -d $B/src-new -p1 -N --dry-run -s < "$p" >/dev/null 2>&1; then patch -d $B/src-new -p1 -N -s < "$p"; SRCDESC="$SRCDESC + $(basename $p)"
  else echo "skip $(basename $p) (already in runtime/src or does not apply)"; fi
done
if ! grep -q sys_gpu $B/src-new/dispatch.c; then
  sed -i 's/^static long (\*const groups\[\])(long, regs_t \*, struct tb \*) = {$/long sys_gpu(long nr, regs_t *c, struct tb *t);   \/* runtime\/gpu\/shim\/sys_gpu.c *\/\n&/' $B/src-new/dispatch.c
  sed -i 's/^\tsys_fs, sys_mem, /\tsys_gpu, sys_fs, sys_mem, /' $B/src-new/dispatch.c
fi
grep -q '^	sys_gpu, sys_fs' $B/src-new/dispatch.c || { echo "hook not applied: dispatch.c changed shape" >&2; exit 1; }
rm -rf $B/src; mv $B/src-new $B/src
gcc -O2 -fPIC -nostdlib -shared -fno-stack-protector -fno-asynchronous-unwind-tables -Wl,-Bsymbolic \
    -Wl,--hash-style=both -Wl,-soname=linux-vdso.so.1 -Wl,--version-script=$RT/vdso/vdso.lds \
    -Wl,-z,max-page-size=4096 -o $B/vdso.so $RT/vdso/vdso.c
(cd $B && xxd -i -n vdso_blob vdso.so > vdso_blob.h)
qcc -Vgcc_ntox86_64 -O2 -Wall -Wno-misleading-indentation -Wno-format-truncation \
    -fno-stack-protector -mfsgsbase -mxsave -Wl,-z,now -I$B/src -I$B/src/shimhdr -I$B \
    -o $B/shimx-gpu $B/src/*.c $G/shim/sys_gpu.c $RT/../src/shimyard/data/shims/qnx_epoll_ionotify.c \
    $RT/../src/shimyard/data/shims/qnx_eventfd.c $RT/../src/shimyard/data/shims/qnx_timerfd.c -lsocket
echo "$SRCDESC + gpu/shim/sys_gpu.c" > $B/shimx-gpu.src
echo "built $B/shimx-gpu ($SRCDESC + gpu/shim/sys_gpu.c)"
