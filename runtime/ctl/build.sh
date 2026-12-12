#!/bin/bash
# Build the shimctl tools for QNX 8.0 x86_64 into runtime/ctl/build.
set -e
cd "$(dirname "$0")"
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null
mkdir -p build
Q="qcc -Vgcc_ntox86_64 -O2 -Wall"
$Q -o build/shimctl src/shimctl.c -lsecpol
$Q -o build/ctlprobe src/ctlprobe.c -lsecpol
$Q -o build/rtdemo src/rtdemo.c
echo "built: $(ls build | tr '\n' ' ')"
