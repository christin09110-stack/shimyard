#!/bin/bash
# vm-boot.sh: (re)boot the shimctl VM ($SHIMYARD_VM/../shimx-ctl, port 2292; or VM=shimx-sec for the secpol
# VM on 2293) and pin its QEMU threads to two P-cores on different physical cores of this hybrid host,
# so the guest's vCPUs do not wander between 4.8 GHz P-cores and 2.5 GHz low-power cores.
VM=${VM:-shimx-ctl}
CPUS=${CPUS:-3,6}
$SHIMYARD_VM/../$VM/vm.sh boot || exit 1
taskset -a -p -c $CPUS "$(cat $SHIMYARD_VM/../$VM/output/qemu.pid)" | tail -1
