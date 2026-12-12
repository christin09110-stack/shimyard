#!/bin/sh
# secpol-test.sh: on/off test of per-app security types (run on the shimx-sec VM as root, from /data/ctl).
# Every attempt is made from inside a Linux program: busybox sh under shimx. Where shimx does not yet
# translate the Linux call (clock set, priority), the Linux shell runs the native ctlprobe, which is
# its child and so has the app's uid, type and abilities. The app runs without -r so that host paths
# are visible: shimx's root view is not a security boundary, the QNX uid and type are.
cd /data/ctl
POL=/proc/boot/secpol.bin
SLOG=$(pidin -f an | awk '/slogger2/ {print $1; exit}')
BB=./busybox
echo "# guest: $(uname -a)"
echo "# date: $(date)"
echo "# slogger2 pid $SLOG (uid 21), procnto pid 1"

ATTEMPTS='
t() { d="$1"; shift; if "$@" >/tmp/t.$$ 2>&1; then r=ALLOWED; else r="REFUSED ($(tail -1 /tmp/t.$$ | sed "s/.*REFUSED //"))"; fi; printf "  %-44s %s\n" "$d" "$r"; rm -f /tmp/t.$$; }
echo "  [inside: $(/data/ctl/ctlprobe show | sed "s/ policy.*//")]"
t "set the clock"                        /data/ctl/ctlprobe clockset
t "raise priority to FIFO 99"            /data/ctl/ctlprobe setprio 99
t "signal slogger2 (system service)"     kill -0 $SLOG
t "signal procnto (pid 1)"               kill -0 1
t "read procnto memory /proc/1/as"       /data/ctl/ctlprobe as 1 r
t "open the serial console /dev/ser1"    /data/ctl/ctlprobe open /dev/ser1 w
t "open the raw disk /dev/hd0"           /data/ctl/ctlprobe open /dev/hd0 r
t "list the other distro root ($OTHER)"  ls $OTHER
t "read the other distro file"           cat $OTHERFILE
'
run_app() { # $1 = label, $2.. = shimctl options ("" = plain shimx as root)
  label=$1; shift
  echo; echo "== $label"
  echo "\$ ${*:+./shimctl $* -- }./shimx $BB sh -c '<attempts>'"
  if [ $# -gt 0 ]; then ./shimctl "$@" -- ./shimx $BB sh -c "$ATTEMPTS"; else ./shimx $BB sh -c "$ATTEMPTS"; fi
}
export SLOG OTHER=/data/distro/alpine/root OTHERFILE=/data/distro/alpine/root/secret
run_app "1 OFF: Linux program as QNX root, no type"
run_app "2 ON: same root, type linux_bb_t" --type linux_bb_t --policy $POL
run_app "3 ON: per-app identity: uid 2002 + type linux_bb_t (app B, the busybox distro)" --uid 2002 --type linux_bb_t --policy $POL

echo; echo "== 4 two Linux apps in two types: A (alpine, uid 2001, linux_alpine_t) vs B (busybox, uid 2002, linux_bb_t)"
PROBE='
t() { d="$1"; shift; if "$@" >/tmp/t.$$ 2>&1; then r=ALLOWED; else r="REFUSED ($(tail -1 /tmp/t.$$ | sed "s/.*REFUSED //"))"; fi; printf "  %-44s %s\n" "$d" "$r"; rm -f /tmp/t.$$; }
echo "  [inside: $(/data/ctl/ctlprobe show | sed "s/ policy.*//")]"
t "signal app B (kill -0 $B)"            kill -0 $B
t "debug-attach app B (/proc/B/as rw)"   /data/ctl/ctlprobe as $B w
t "read app B memory (/proc/B/as r)"     /data/ctl/ctlprobe as $B r
t "freeze app B threads"                 /data/ctl/ctlprobe hold $B
t "list app B root /data/distro/bb"      ls /data/distro/bb
t "terminate app B (kill -TERM, last)"   kill -TERM $B
'
startB() { ./shimctl --uid 2002 --type linux_bb_t --policy $POL -- ./shimx $BB sleep 30 & B=$!; export B; sleep 1
  echo "\$ (app B) ./shimctl --uid 2002 --type linux_bb_t -- ./shimx $BB sleep 30   -> pid $B"; }
alive() { sleep 0.3; kill -0 $B 2>/dev/null && echo "  app B alive afterwards: yes" || echo "  app B alive afterwards: NO"; kill -9 $B 2>/dev/null; wait $B 2>/dev/null; }
echo "-- 4a OFF: app A as QNX root, no type"
startB; ./shimx $BB sh -c "$PROBE"; alive
echo "-- 4b ON: app A with its identity: ./shimctl --uid 2001 --type linux_alpine_t"
startB; ./shimctl --uid 2001 --type linux_alpine_t --policy $POL -- ./shimx $BB sh -c "$PROBE"; alive
echo; echo "== (secure mode: policy pushed by secpolpush at boot, no secpolgenerate)"
true
