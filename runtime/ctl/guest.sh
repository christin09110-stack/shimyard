#!/bin/bash
# guest.sh put <file>... | run '<cmd>'  -- talk to the shimctl VM ($SHIMYARD_VM/../shimx-ctl, port 2292,
# or SHIMCTL_PORT=2293 for the secpol VM $SHIMYARD_VM/../shimx-sec); files land in /data/ctl
P=${SHIMCTL_PORT:-2292}
K="-i $SHIMYARD_KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR"
case "$1" in
put) shift; scp -O -P $P $K "$@" root@127.0.0.1:/data/ctl/ ;;
run) shift; ssh -p $P $K root@127.0.0.1 "$@" ;;
esac
