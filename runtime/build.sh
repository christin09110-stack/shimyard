#!/bin/bash
# Build shimx for QNX 8.0 x86_64 and the host-side site checker.
set -e
cd "$(dirname "$0")"
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null
mkdir -p build
# the vDSO: a freestanding, relocation-free shared object, embedded into shimx
gcc -O2 -fPIC -nostdlib -shared -fno-stack-protector -fno-asynchronous-unwind-tables -Wl,-Bsymbolic \
    -Wl,--hash-style=both -Wl,-soname=linux-vdso.so.1 -Wl,--version-script=vdso/vdso.lds \
    -Wl,-z,max-page-size=4096 -o build/vdso.so vdso/vdso.c
(cd build && xxd -i -n vdso_blob vdso.so > vdso_blob.h)
qcc -Vgcc_ntox86_64 -O2 -Wall -Wno-misleading-indentation -Wno-format-truncation \
    -fno-stack-protector -mfsgsbase -mxsave -Wl,-z,now -Isrc -Isrc/shimhdr -Ibuild \
    -o build/shimx src/*.c gpu/shim/sys_gpu.c ../src/shimyard/data/shims/qnx_epoll_ionotify.c \
    ../src/shimyard/data/shims/qnx_eventfd.c ../src/shimyard/data/shims/qnx_timerfd.c -lsocket
gcc -O2 -Wall -o build/sitecheck tools/sitecheck.c src/x86len.c
echo "built build/shimx (QNX x86_64) and build/sitecheck (host)"
