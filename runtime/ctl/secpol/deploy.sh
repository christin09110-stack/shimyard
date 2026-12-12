#!/bin/bash
# deploy.sh: (re)build the secure-mode secpol VM ($SHIMYARD_VM/../shimx-sec, port 2293) with policy-full.txt,
# boot it, and install shimx, shimctl, ctlprobe, busybox and the two distro roots
# (/data/distro/alpine uid 2001, /data/distro/bb uid 2002, both mode 700).
# Needs: ../build (./build.sh), runtime/build/shimx, a verified Alpine work dir (WORK=...), BUSYBOX=path.
set -e
cd "$(dirname "$0")"
./build-policy.sh >/dev/null
$SHIMYARD_VM/../shimx-sec/vm.sh stop || true
P="$PWD/policy-full.txt"
(cd $SHIMYARD_VM/../shimx-sec && source ~/qnx800/qnxsdp-env.sh >/dev/null && mkqnximage --secpol=secure --policy="$P" --build >/dev/null)
cd ..
VM=shimx-sec CPUS=${CPUS:-8,10} ./vm-boot.sh
export SHIMCTL_PORT=2293
./guest.sh run 'mkdir -p /data/ctl'
./guest.sh put build/shimctl build/ctlprobe "$BUSYBOX" secpol/secpol-test.sh ../build/shimx
(cd ../distro && ./shimyard-distro install alpine --work "$WORK" --port 2293 --root /data/distro/alpine --uid 2001)
./guest.sh run 'cd /data/ctl && chmod +x shimctl ctlprobe busybox shimx; mkdir -p /data/distro/bb/bin /data/distro/bb/etc && cp busybox /data/distro/bb/bin/ && echo "alpine secret" > /data/distro/alpine/root/secret && chown 2001:2001 /data/distro/alpine/root/secret && chown -R 2002:2002 /data/distro/bb && chmod 700 /data/distro/bb && echo deployed'
