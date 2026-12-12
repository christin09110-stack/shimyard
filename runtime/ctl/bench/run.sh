#!/bin/sh
# bench/run.sh: process start cost, run on the guest from /data/ctl (needs shimx, ltiny, qtiny,
# lforkexec, lvforkexec, qforkexec, qspawn there). N rounds each (default 300).
cd /data/ctl
N=${N:-300}
echo "# guest: $(uname -a)"
echo "# date: $(date)"
run() { echo "\$ $*"; "$@"; }
echo "## native QNX parent, native QNX child"
run ./qforkexec $N ./qtiny
run ./qspawn $N ./qtiny
echo "## native QNX parent, Linux child under shimx (what a QNX supervisor pays per Linux program)"
run ./qspawn $N ./shimx ./ltiny
echo "## Linux parent under shimx: fork/vfork + execve + wait4 of a static Linux child"
run ./shimx ./lforkexec $N ./ltiny
run ./shimx ./lvforkexec $N ./ltiny
echo "## Linux parent under shimx, native QNX child"
run ./shimx ./lforkexec $N ./qtiny
