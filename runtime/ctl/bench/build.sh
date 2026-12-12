#!/bin/bash
# Build the bench programs: Linux ones with the host gcc (static), QNX ones with qcc.
set -e
cd "$(dirname "$0")"
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null
mkdir -p build
gcc -static -O2 -o build/lspin lspin.c
gcc -static -nostdlib -O2 -o build/ltiny ltiny.c
gcc -static -O2 -o build/lforkexec forkexec.c
gcc -static -O2 -DUSE_VFORK -o build/lvforkexec forkexec.c
Q="qcc -Vgcc_ntox86_64 -O2 -Wall"
$Q -o build/qtiny qtiny.c
$Q -static -o build/qtiny-static qtiny.c 2>/dev/null || true
$Q -o build/qforkexec forkexec.c
$Q -o build/qspawn qspawn.c
ls -la build
