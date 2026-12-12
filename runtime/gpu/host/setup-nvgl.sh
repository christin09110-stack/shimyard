#!/bin/bash
# Host, no sudo: make EGL/GBM on the NVIDIA RTX 5000 usable by QEMU (virgl) without installing anything.
# Ubuntu has only NVIDIA's compute/encode/decode libraries installed, so host EGL finds just Mesa
# (Intel Arc + llvmpipe). This unpacks the GL user-space of the SAME driver version as the loaded
# kernel module (595.112.07) into $SHIMYARD_VM/../shimx-gpu/nvgl and writes env.sh pointing glvnd, the EGL
# external-platform loader and GBM at it. Check: . env.sh; eglinfo -B -p gbm  -> NVIDIA.
set -e
N=$SHIMYARD_VM/../shimx-gpu/nvgl; mkdir -p "$N/deb"; cd "$N/deb"
V=595.112.07-0ubuntu0.26.04.1
grep -q "595.112.07" /proc/driver/nvidia/version || { echo "kernel module is not 595.112.07: pick the matching package version" >&2; exit 1; }
apt-get download libnvidia-gl-595=$V libnvidia-extra-595=$V
cd "$N"; rm -rf root; for d in deb/libnvidia-gl-595_*.deb deb/libnvidia-extra-595_*.deb; do dpkg -x "$d" root; done
L=$N/root/usr/lib/x86_64-linux-gnu
/sbin/ldconfig -n "$L"; ln -sf libnvidia-egl-gbm.so.1.1.3 "$L/libnvidia-egl-gbm.so.1"
mkdir -p egl_vendor.d egl_ext.d
printf '{"file_format_version":"1.0.0","ICD":{"library_path":"%s/libEGL_nvidia.so.0"}}\n' "$L" > egl_vendor.d/10_nvidia.json
printf '{"file_format_version":"1.0.0","ICD":{"library_path":"%s/libnvidia-egl-gbm.so.1"}}\n' "$L" > egl_ext.d/15_nvidia_gbm.json
cat > env.sh <<E2
# source this: host EGL/GBM on the NVIDIA GPU from user-extracted libnvidia-gl-595 + libnvidia-extra-595
export LD_LIBRARY_PATH=$L\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}
export __EGL_VENDOR_LIBRARY_FILENAMES=$N/egl_vendor.d/10_nvidia.json
export __EGL_EXTERNAL_PLATFORM_CONFIG_DIRS=$N/egl_ext.d
export GBM_BACKENDS_PATH=$L/gbm
export GBM_BACKEND=nvidia-drm
E2
sha256sum deb/*.deb
. ./env.sh; eglinfo -B -p gbm | grep -E "vendor|renderer" | head -3
