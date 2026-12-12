#!/bin/sh
# Copy the Linux uapi DRM headers that probe/drmprobe.c includes (drm.h, drm_mode.h, virtgpu_drm.h)
# from the build host's kernel headers (Debian/Ubuntu: package linux-libc-dev, /usr/include/drm).
set -e
cd "$(dirname "$0")"; mkdir -p drm
for h in drm.h drm_mode.h virtgpu_drm.h; do cp "${DRM_INCLUDE:-/usr/include/drm}/$h" drm/; done
echo "copied: $(ls drm | tr '\n' ' ')"
