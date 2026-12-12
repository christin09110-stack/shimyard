#!/bin/sh
# Runs on the QNX guest: every test of LTP's runtest/syscalls under shimx, one at a time.
# usage: sh run_ltp.sh [list] [timeout]   (list: lines "name command args", default /lx/opt/ltp/syscalls.list)
# env: OUT (default /lx/tmp/ltp), SHIMX (default /data/rt/shimx), RESUME=1 to append
# Output: $OUT/results.txt, one line per test: name <exit status> <seconds>, plus logs/<name>.log
LIST=${1:-/lx/opt/ltp/syscalls.list}
TMO=${2:-120}
OUT=${OUT:-/lx/tmp/ltp}
SHIMX=${SHIMX:-/data/rt/shimx}
mkdir -p $OUT/logs
[ -n "$RESUME" ] || : > $OUT/results.txt
LXENV="LTPROOT=/opt/ltp TMPDIR=/tmp PATH=/opt/ltp/testcases/bin:/bin:/usr/bin LTP_TIMEOUT_MUL=2 HOME=/root"
while read name cmd args; do
	case "$name" in ''|'#'*) continue ;; esac
	s=$(date +%s)
	if [ -e /lx/opt/ltp/testcases/bin/$cmd ]; then
		timeout -k 5 $TMO env $LXENV $SHIMX -r /lx /opt/ltp/testcases/bin/$cmd $args > $OUT/logs/$name.log 2>&1 < /dev/null
	else
		timeout -k 5 $TMO env $LXENV $SHIMX -r /lx /bin/sh -c "$cmd $args" > $OUT/logs/$name.log 2>&1 < /dev/null
	fi
	rc=$?
	e=$(date +%s)
	echo "$name $rc $((e - s))" >> $OUT/results.txt
done < $LIST
echo DONE >> $OUT/results.txt
