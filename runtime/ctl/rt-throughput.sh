#!/bin/sh
# rt-throughput.sh: the Linux program's own throughput inside its budget, and two Linux apps
# ("distros") with different budgets on CPU 0 next to a QNX worker (RR 20). RT loop as in rt-budget.sh.
# lspin is a static glibc Linux program that counts loop iterations for N seconds and prints the rate.
cd /data/ctl
S=${SECS:-10}
W=${WORK:-300}
echo "# guest: $(uname -a)"
echo "# date: $(date)"
run() { label=$1; shift; echo; echo "\$ ./rtdemo --secs $S --work-us $W --instances 1 --label \"$label\" $*"; eval ./rtdemo --secs $S --work-us $W --instances 1 --label "\"$label\"" "$@"; }
run "T0 Linux lspin on CPU 0, FIFO 30, no budget, no QNX worker" --worker-prio 0 -- ./shimctl --cpus 1 --prio 30f -- ./shimx ./lspin $S nobudget-noworker
run "T1 Linux lspin on CPU 0, FIFO 30, no budget (QNX worker RR 20 starves)" -- ./shimctl --cpus 1 --prio 30f -- ./shimx ./lspin $S nobudget
run "T2 budget 50% of 10 ms" -- ./shimctl --cpus 1 --prio 30f --budget 50 -- ./shimx ./lspin $S budget50
run "T3 budget 25% of 10 ms" -- ./shimctl --cpus 1 --prio 30f --budget 25 -- ./shimx ./lspin $S budget25
run "T4 two distros on CPU 0: app A budget 40%, app B budget 10%" -- sh -c "'./shimctl --cpus 1 --prio 30f --budget 40 -- ./shimx ./lspin $S appA-40 & ./shimctl --cpus 1 --prio 30f --budget 10 -- ./shimx ./lspin $S appB-10 & wait'"
