#!/bin/bash
# Build the Linux root for the GPU work: $SHIMYARD_VM/../shimx-gpu/lxroot -> lxroot-gpu.img (qnx6), mounted
# on the guest at /lx by $SHIMYARD_VM/../shimx-gpu/vm.sh.
#  - base: the core runtime's root (glibc, CPython 3.12 in /opt/python, busybox), ltp/onnx left out
#  - Mesa 26.0.8 exactly as Ubuntu ships it on this host (libEGL/libGL/libGLES glvnd, libEGL_mesa,
#    libgallium with the virtio_gpu (virgl) driver, libgbm), copied unmodified with its ldd closure,
#    plus mesa-utils' eglinfo and es2_info
#  - a static /sys tree for the virtio GPU (libdrm's device enumeration reads it), see sysfs() below
#  - optional: /opt/gl (Python wheels, see fetch-wheels.sh) if present in $W
set -e
G=$(cd "$(dirname "$0")/.." && pwd)
D=$SHIMYARD_VM/../shimx-gpu; R=$D/lxroot; BASE=$SHIMYARD_VM/../shimx-rt/lxroot; W=$D/wheels/site
H=/usr/lib/x86_64-linux-gnu
rm -rf "$R.new"; mkdir -p "$R.new"
for d in bin etc lib lib64 root; do cp -a --reflink=auto "$BASE/$d" "$R.new/"; done
mkdir -p "$R.new/opt" "$R.new/tmp" "$R.new/usr/bin" "$R.new/usr/lib/x86_64-linux-gnu/dri" "$R.new/usr/share/glvnd/egl_vendor.d"
chmod 1777 "$R.new/tmp"
cp -a --reflink=auto "$BASE/opt/python" "$R.new/opt/"

# Mesa + glvnd + closure (each library under its SONAME, the file itself unmodified)
L=$R.new/usr/lib/x86_64-linux-gnu
roots="/usr/bin/eglinfo /usr/bin/es2_info $H/libEGL.so.1 $H/libEGL_mesa.so.0 $H/dri/libdril_dri.so $H/libgallium-26.0.8-1ubuntu0.3.so
       $H/libGL.so.1 $H/libGLESv2.so.2 $H/libGLX_mesa.so.0 $H/libGLX.so.0 $H/libgbm.so.1 $H/gbm/dri_gbm.so"
libs=$(for f in $roots; do ldd "$f" | awk '/=>/ {print $1" "$3}'; done | sort -u)
echo "$libs" | while read -r so path; do
  [ -n "$path" ] || continue
  [ -e "$R.new/lib/x86_64-linux-gnu/$so" ] && continue     # glibc & co: already in the base root
  cp -L --reflink=auto "$path" "$L/$so"
done
for f in libEGL.so.1 libEGL_mesa.so.0 libGL.so.1 libGLESv2.so.2 libGLX_mesa.so.0 libGLX.so.0 libgbm.so.1 libGLdispatch.so.0 libgallium-26.0.8-1ubuntu0.3.so; do
  cp -L --reflink=auto "$H/$f" "$L/$f"
done
ln -sf libEGL.so.1 "$L/libEGL.so"; ln -sf libGL.so.1 "$L/libGL.so"; ln -sf libGLESv2.so.2 "$L/libGLESv2.so"
cp -L "$H/dri/libdril_dri.so" "$L/dri/libdril_dri.so"
for n in virtio_gpu swrast kms_swrast; do ln -sf libdril_dri.so "$L/dri/${n}_dri.so"; done
mkdir -p "$L/gbm"; cp -L "$H/gbm/dri_gbm.so" "$L/gbm/"
cp /usr/share/glvnd/egl_vendor.d/50_mesa.json "$R.new/usr/share/glvnd/egl_vendor.d/"
cp -L /usr/bin/eglinfo /usr/bin/es2_info "$R.new/usr/bin/"
[ -d /usr/share/drirc.d ] && cp -a /usr/share/drirc.d "$R.new/usr/share/"

# /sys: the virtio GPU as libdrm expects it on Linux. Identity from the guest's `pci-tool -v`
# (B000:D04:F00, vid/did 1af4/1050 "Virtio 1.0 GPU", class 03/00/00). Relative links only, so they
# resolve inside the root.
sysfs() {
  local S=$R.new/sys P=devices/pci0000:00/0000:00:04.0
  mkdir -p "$S/$P/drm/card0" "$S/$P/drm/renderD128" "$S/dev/char" "$S/bus/pci/devices" "$S/bus/pci/drivers/virtio-pci" "$S/class/drm"
  printf 'DRIVER=virtio-pci\nPCI_CLASS=30000\nPCI_ID=1AF4:1050\nPCI_SUBSYS_ID=1AF4:1100\nPCI_SLOT_NAME=0000:00:04.0\nMODALIAS=pci:v00001AF4d00001050sv00001AF4sd00001100bc03sc00i00\n' > "$S/$P/uevent"
  echo 0x1af4 > "$S/$P/vendor"; echo 0x1050 > "$S/$P/device"; echo 0x1af4 > "$S/$P/subsystem_vendor"
  echo 0x1100 > "$S/$P/subsystem_device"; echo 0x01 > "$S/$P/revision"; echo 0x030000 > "$S/$P/class"; echo 1 > "$S/$P/boot_vga"
  # 64-byte PCI config header: vendor, device, cmd/status, rev 01, class 03 00 00, subsys 1af4:1100
  python3 -c 'import struct,sys; h=bytearray(256); struct.pack_into("<HH",h,0,0x1af4,0x1050); h[8]=1; h[9]=0; h[10]=0; h[11]=3; struct.pack_into("<HH",h,0x2c,0x1af4,0x1100); sys.stdout.buffer.write(h)' > "$S/$P/config"
  ln -sfn ../../../bus/pci "$S/$P/subsystem"
  ln -sfn ../../../bus/pci/drivers/virtio-pci "$S/$P/driver"
  for n in card0:0 renderD128:128; do
    local name=${n%%:*} min=${n##*:}
    printf 'MAJOR=226\nMINOR=%s\nDEVNAME=dri/%s\n' "$min" "$name" > "$S/$P/drm/$name/uevent"
    echo "226:$min" > "$S/$P/drm/$name/dev"
    ln -sfn ../.. "$S/$P/drm/$name/device"
    ln -sfn ../../$P/drm/$name "$S/dev/char/226:$min"
    ln -sfn ../../$P/drm/$name "$S/class/drm/$name"
  done
  ln -sfn ../../../$P "$S/bus/pci/devices/0000:00:04.0"
}
sysfs

[ -d "$W" ] && { mkdir -p "$R.new/opt/gl"; cp -a --reflink=auto "$W" "$R.new/opt/gl/"; }
mkdir -p "$R.new/opt/gl"; cp "$G"/demo/*.py "$R.new/opt/gl/"
[ -d "$G/lxroot/files" ] && cp -a "$G/lxroot/files/." "$R.new/"

rm -rf "$R"; mv "$R.new" "$R"
du -sh "$R"
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null
printf '[num_sectors=6291456]\n[uid=0 gid=0 -followlink]\n/=%s\n' "$R" > "$D/lxroot-gpu.build"   # 3 GiB
mkqnx6fsimg "$D/lxroot-gpu.build" "$D/lxroot-gpu.img.new" && mv "$D/lxroot-gpu.img.new" "$D/lxroot-gpu.img"
ls -la "$D/lxroot-gpu.img"
