#!/bin/bash
# Run the QNX build of mavlink-router on the QNX 8.0 QEMU target and route real MAVLink v2 frames.
# usage: run-on-target.sh <ssh port> <mavlink-routerd binary> <mavtest binary>
# Builds: see README.md (qnx-port.cross, ninja -C b3 src/mavlink-routerd; mavtest.c with qcc).
set -e
port=${1:?ssh port}; router=${2:?mavlink-routerd}; mavtest=${3:?mavtest}
opts=(-i "${PORTSCOUT_KEY:?set PORTSCOUT_KEY to the target root key}" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
scp -q -P "$port" "${opts[@]}" "$router" "$mavtest" root@127.0.0.1:/tmp/
ssh -p "$port" "${opts[@]}" root@127.0.0.1 'sh -s' <<'TARGET'
cd /tmp
echo "== target: $(uname -a)"
echo "== ldd mavlink-routerd"; ldd ./mavlink-routerd 2>&1 | sed -n 1,10p

echo; echo "== 1. UDP -> UDP: 500 HEARTBEATs (sysid 42) into 127.0.0.1:14550, receiver on 14560"
./mavlink-routerd -t 0 -r -e 127.0.0.1:14560 127.0.0.1:14550 > r1.log 2>&1 &
R=$!; sleep 1
./mavtest udp-recv 14560 9 > recv1.txt &
V=$!; sleep 1
./mavtest udp-send 127.0.0.1 14550 500 42 10
wait $V; cat recv1.txt
sleep 1; kill $R; sleep 1
echo "-- router log (stats come from the -r report timer, a timerfd on QNX):"
cat r1.log
echo "-- pulse-thread check while running: pidin threads of mavlink-routerd"
./mavlink-routerd -t 0 -e 127.0.0.1:14560 127.0.0.1:14550 > /dev/null 2>&1 &
R=$!; sleep 1; pidin -p $R -F "%a %b %N %p %J" 2>&1 | head -6; kill $R; sleep 1

echo; echo "== 2. UART (pty /dev/ttyp0 at 921600) -> UDP: 300 HEARTBEATs (sysid 7) written to /dev/ptyp0"
./mavtest dev-send /dev/ptyp0 300 7 10 3000 > send2.txt &   # master first, frames after 3 s
S=$!; sleep 0.5
./mavlink-routerd -t 0 -r -e 127.0.0.1:14561 /dev/ttyp0:921600 > r2.log 2>&1 &
R=$!; sleep 1
./mavtest dev-info /dev/ttyp0
./mavtest udp-recv 14561 7 > recv2.txt &
V=$!
wait $S; cat send2.txt
wait $V; cat recv2.txt
sleep 1; kill $R; sleep 1
echo "-- router log:"; cat r2.log
TARGET
