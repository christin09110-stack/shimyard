#!/bin/sh
# rt-onnx.sh: the headline on/off. The unmodified ONNX Runtime wheel runs a YOLOX detector under
# shimx flat out on every CPU, while the QNX control loop (FIFO 70, CPU 1, 1 ms period, WORK us of
# computation) runs beside it. OFF: the detector asks for FIFO 99 (what a careless Linux
# service does). ON: the same request inside the shimctl envelope (ceiling 63 + sporadic budget).
#
#   DETECTOR='env PYTHONPATH=/opt/onnx/site ./shimx-core -r /lx /opt/python/bin/python3 -s /opt/onnx/stage/onnx_loop.py /opt/onnx/stage/yolox_nano.onnx /opt/onnx/stage/dog.jpg' sh rt-onnx.sh
#   (onnx_loop.py = runtime/ctl/bench/onnx_loop.py copied next to yolox_demo.py; shimx-core = runtime/build/shimx)
#
# DETECTOR is the command line that runs the detector under shimx (as
# runtime/demos/onnx/ documents it); it must print its frames/s to stdout as it goes, since the
# harness kills it after SECS seconds. BUDGET (default 50) and PERIOD (ms, default 10) set the budget.
cd /data/ctl
S=${SECS:-20}
W=${WORK:-300}
B=${BUDGET:-50}
P=${PERIOD:-10}
[ -n "$DETECTOR" ] || { echo "set DETECTOR to the detector command line (see runtime/demos/onnx/)" >&2; exit 2; }
echo "# guest: $(uname -a)"
echo "# date: $(date)"
echo "# detector: $DETECTOR"
run() { label=$1; shift; echo; echo "\$ ./rtdemo --secs $S --work-us $W --instances 1 --label \"$label\" $*"; eval ./rtdemo --secs $S --work-us $W --instances 1 --label "\"$label\"" "$@"; }
run "O1 baseline: RT loop alone"
run "O2 detector alone-ish: no envelope, normal priority 10" -- ./shimctl --prio 10r -- $DETECTOR
run "O3 OFF: detector asks FIFO 99, every CPU, no envelope" -- ./shimctl --prio 99f -- $DETECTOR
run "O4 ON: same request, ceiling 63 + budget $B% of $P ms, every CPU" -- ./shimctl --max-prio 63 --prio 99f --budget $B --period $P -- $DETECTOR
run "O5 ON: CPU 0 only, ceiling 63 + budget $B% of $P ms" -- ./shimctl --cpus 1 --max-prio 63 --prio 99f --budget $B --period $P -- $DETECTOR
