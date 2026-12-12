#!/bin/bash
# gpu-sample.sh OUT.csv -- CMD...: sample the host NVIDIA GPU (utilisation, power, SM clock, memory)
# every 500 ms from 3 s before CMD until 3 s after it, then print a one-line summary.
out=$1; shift; [ "$1" = -- ] && shift
nvidia-smi --query-gpu=timestamp,utilization.gpu,power.draw,clocks.sm,memory.used --format=csv,nounits -lms 500 > "$out" &
sp=$!; sleep 3; "$@"; rc=$?; sleep 3; kill $sp; wait $sp 2>/dev/null
awk -F', ' 'NR>1 { n++; if ($2 > 50) busy++; if ($3 > maxp) maxp = $3; if (n <= 4) idle += $3 }
  END { printf "samples %d, GPU >50%% busy in %d (%.1f s), idle power %.2f W, peak power %.2f W\n", n, busy, busy * 0.5, idle / 4, maxp }' "$out"
exit $rc
