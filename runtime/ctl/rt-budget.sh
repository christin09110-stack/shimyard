#!/bin/sh
# rt-budget.sh: on/off measurement for CPU budgets (run on the guest from /data/ctl, as root).
# QNX control loop: FIFO 70 on CPU 1, high-resolution timer every 1 ms, WORK us (default 300) of
# computation per period. QNX worker: RR 20 on CPU 0. Idle burners at priority 1 keep the vCPUs awake.
# The Linux program under shimx runs one copy per CPU ({mask} = that copy's CPU).
cd /data/ctl
S=${SECS:-10}
W=${WORK:-300}
SPIN='./shimx ./busybox sh -c "while :; do :; done"'
echo "# guest: $(uname -a)"
echo "# date: $(date)"
run() { label=$1; shift; echo; echo "\$ ./rtdemo --secs $S --work-us $W --label \"$label\" $*"; eval ./rtdemo --secs $S --work-us $W --label "\"$label\"" "$@"; }
run "A baseline: no Linux program"
run "B off: Linux spinner asks FIFO 99, one per CPU, no envelope" -- ./shimctl --cpus {mask} --prio 99f -- $SPIN
run "C ceiling only (--max-prio 63), one per CPU" -- ./shimctl --cpus {mask} --max-prio 63 --prio 99f -- $SPIN
run "D sporadic budget only at FIFO 99 (25% of 10 ms), one per CPU" -- ./shimctl --cpus {mask} --prio 99f --budget 25 --period 10 -- $SPIN
run "E ceiling 63 + budget 25% of 10 ms, one per CPU" -- ./shimctl --cpus {mask} --max-prio 63 --prio 99f --budget 25 --period 10 -- $SPIN
run "F full envelope: CPU 0 only, ceiling 63, budget 25% of 10 ms" -- ./shimctl --cpus 1 --max-prio 63 --prio 99f --budget 25 --period 10 -- $SPIN
