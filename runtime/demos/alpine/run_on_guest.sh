#!/bin/sh
# Alpine 3.25 minirootfs (fetched and signature-checked by runtime/distro/shimyard-distro, unpacked
# with QNX tar into /lx/alpine) driven entirely by its own Linux binaries under shimx on QNX 8.0.
# Run on the guest: sh run_on_guest.sh
R=${R:-/lx/alpine}
S="/data/rt/shimx -r $R"
echo "nameserver 10.0.2.3" > $R/etc/resolv.conf          # QEMU user-net DNS
run() { echo "\$ shimx -r $R $*"; $S "$@"; echo "[exit $?]"; }
run /bin/sh -c 'echo hello from Alpine $(cat /etc/alpine-release); uname -a; ls /; ls -l /bin/sh'
run /sbin/apk --version
run /sbin/apk update
run /sbin/apk add jq curl nginx
run /bin/sh -c 'echo {\"shimx\":[\"qnx\",8]} | jq -c .shimx; nginx -v; curl --version | head -1'
run /bin/sh -c 'curl -sS -o /dev/null -w "HTTPS GET %{http_code} from %{remote_ip}\n" https://dl-cdn.alpinelinux.org/alpine/latest-stable/main/x86_64/APKINDEX.tar.gz'
