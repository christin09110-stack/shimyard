#!/bin/bash
# vm.sh stop|boot|ssh : private copy of the shimx VM for the GPU work (ssh on 127.0.0.1:2481).
# Disks: hd0 = QNX system (copy of shimx-rt), hd1 = gfx.img (qnx6, Screen/virgl stack, mounted /gpu),
#        hd2 = lxroot-gpu.img (qnx6 Linux root for shimx, mounted /lx) if present.
# GPU: virtio-vga-gl, egl-headless. GPU=nvidia (default) renders virgl on the RTX 5000 through
#      user-extracted NVIDIA GL libs (nvgl/env.sh); GPU=intel uses the host's default (Intel Arc).
D=$SHIMYARD_VM/../shimx-gpu; V=$D/output
K="-i $SHIMYARD_KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=5"
stop() { p=$(cat $V/qemu.pid 2>/dev/null); [ -n "$p" ] || return 0; kill "$p" 2>/dev/null; for i in $(seq 30); do kill -0 "$p" 2>/dev/null || return 0; sleep 1; done; return 1; }
boot() {
  stop || return 1; : > $V/serial.log; cd $D || return 1
  mac=52:54:00:6a:9e:93
  GPU=${GPU:-nvidia}
  if [ "$GPU" = nvidia ]; then . $D/nvgl/env.sh; disp=egl-headless,rendernode=/dev/dri/renderD129
  else disp=egl-headless,rendernode=/dev/dri/renderD128; fi
  extra=(); [ -f $D/lxroot-gpu.img ] && extra=(-drive file=$D/lxroot-gpu.img,format=raw,if=ide,index=2,id=drv2)
  nohup qemu-system-x86_64 -name shimx-gpu -pidfile output/qemu.pid -serial file:output/serial.log \
    -monitor unix:output/monitor.sock,server=on,wait=off \
    -m 3G -smp 2 --enable-kvm --cpu host -drive file=output/disk-qemu,format=raw,if=ide,index=0,id=drv0 \
    -drive file=gfx.img,format=raw,if=ide,index=1,id=drv1 "${extra[@]}" \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2481-:22 -device virtio-net-pci,netdev=net0,mac=$mac \
    -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
    -vga none -device virtio-vga-gl -display $disp \
    -kernel output/ifs.bin > output/qemu.out 2>&1 &
  for i in $(seq 60); do grep -q "Startup complete" output/serial.log 2>/dev/null && break; sleep 1; done
  for i in $(seq 40); do ssh -p 2481 $K root@127.0.0.1 true 2>/dev/null && break; sleep 2; done
  ssh -p 2481 $K root@127.0.0.1 'mount -t qnx6 /dev/hd1 /gpu && echo "/gpu mounted"; [ -e /dev/hd2 ] && mount -t qnx6 /dev/hd2 /lx && echo "/lx mounted"; true'
}
# start QNX Screen + drm-virtio on the virgl stack in /gpu (needed before any GPU use)
screen_up() { ssh_ 'pidin ar | grep -q "[s]creen -c" && { echo "screen already up"; exit 0; }; export LD_LIBRARY_PATH=/gpu/usr/lib:/gpu/usr/lib/dll PATH=/gpu/usr/bin:$PATH; screen -c /gpu/graphics.conf > /tmp/screen.log 2>&1 & for i in 1 2 3 4 5 6 7 8 9 10; do [ -e /dev/dri/renderD128 ] && break; sleep 1; done; ls /dev/dri'; }
ssh_() { ssh -p 2481 $K root@127.0.0.1 "$@"; }
put() { dst=$1; shift; scp -P 2481 $K "$@" root@127.0.0.1:$dst; }
get() { scp -P 2481 $K root@127.0.0.1:"$1" "$2"; }
case $1 in ssh) shift; ssh_ "$@";; *) "$@";; esac
