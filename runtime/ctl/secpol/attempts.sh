# attempts.sh: what a Linux shell tries against the rest of the QNX system (run under shimx)
t() { d="$1"; shift; if "$@" >/dev/null 2>&1; then r=ALLOWED; else r=REFUSED; fi; printf "  %-40s %s\n" "$d" "$r"; }
SLOG=$(cat /data/v2/slogger2.pid)   # written by root before the run
echo "  running as $(./ctlprobe show | cut -d' ' -f2,5)"
t "raise its priority to FIFO 99"         ./ctlprobe setprio 99
t "signal slogger2, a system service"     kill -0 $SLOG
t "open the serial console /dev/ser1"     ./ctlprobe open /dev/ser1 w
t "open the raw disk /dev/hd0"            ./ctlprobe open /dev/hd0 r
t "read procnto's memory /proc/1/as"      ./ctlprobe as 1 r
t "list the Alpine distro's root"         ls /data/distro/alpine/root
