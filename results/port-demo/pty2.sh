#!/bin/sh
cd /tmp
echo "=== 1. serial path: microcom on /dev/ttyp0 at 230400 baud, the pty master plays the device"
: > mc.log; : > mc.out
exec 3<>/dev/ptyp0
/tmp/microcom -f -o -p /dev/ttyp0 -s 230400 -l /tmp/mc.log > /tmp/mc.out 2>&1 &
MC=$!
sleep 1
echo "--- stty -a < /dev/ttyp0 while microcom holds it:"
stty -a < /dev/ttyp0 2>&1 | head -6
echo "device: hello from the other end of /dev/ptyp0" >&3
echo "device: line two" >&3
sleep 1
kill $MC; sleep 1
echo "--- what microcom printed:"; cat /tmp/mc.out
echo "--- microcom -l logfile:"; cat /tmp/mc.log
exec 3>&-
echo
echo "=== 2. telnet (RFC 2217) path over io-sock: microcom -t 10.0.2.2:2337 (the Linux host)"
/tmp/microcom -o -t 10.0.2.2:2337 > /tmp/mt.out 2>&1 &
MT=$!
sleep 3
kill $MT; sleep 1
cat /tmp/mt.out
