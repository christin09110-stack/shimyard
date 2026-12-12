#!/bin/bash
# guest.sh put <file>... | run '<cmd>'  -- talk to a runtime VM; files land in /data/rt
# GUEST_PORT=2291 (default, $SHIMYARD_VM/../shimx-rt) or 2294 ($SHIMYARD_VM/../shimx-rt2)
P=${GUEST_PORT:-2291}
K="-i $SHIMYARD_KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR"
case "$1" in
put) shift; scp -O -P $P $K "$@" root@127.0.0.1:/data/rt/ ;;
run) shift; ssh -p $P $K root@127.0.0.1 "$@" ;;
esac
