# GPU on QNX 8.0: native GLES, and unmodified Linux GL programs through shimx

Everything here was measured on 2026-12-12 on a QNX 8.0.0 x86_64 guest (QEMU/KVM, private VM
`$SHIMYARD_VM/../shimx-gpu`, ssh 127.0.0.1:2481). Outputs are in `results/`.

## What works

| # | What | Renderer string seen by the program | Evidence |
|---|---|---|---|
| 1 | Host QEMU renders virgl on the **NVIDIA RTX 5000** (no sudo, nothing installed) | host `eglinfo -B -p gbm`: `NVIDIA RTX 5000 Ada Generation Laptop GPU/PCIe/SSE2` | `results/01-*.txt`: `nvidia-smi` lists `qemu-system-x86_64` as a graphics process |
| 2 | QNX Screen + QNX's own virtio GPU driver (`drm-virtio`, apk `qnx-screen-virtio` 8.0.5), QNX `egl-configs` | EGL vendor `Mesa Project`, device `/dev/dri/renderD128` | `results/02-qnx-egl-configs.txt` |
| 3 | A native QNX GLES2 program (`native/gles_scene.c`, built with qcc) ray-marching a scene, `glReadPixels`, PNG | `virgl (NVIDIA RTX 5000 Ada Generation Laptop GPU/PCIe/SSE2)`, `OpenGL ES 3.2 Mesa 25.1.9` | `results/03-qnx-gles-scene-nvidia.png`, `-1080p-nvidia.png`; 1080p: 3.55 ms/frame; host GPU 0 % -> 100 %, 9.2 W -> 16.6 W during the run (`03-nvidia-smi-during-bench.csv`) |
| 4 | Linux DRM ioctls from a QNX process, Linux numbering, bits 30/31 swapped, through `devctl()` | `name="virtio_gpu"` from DRM_IOCTL_VERSION | `results/04-drmprobe.txt`: 24 calls, 0 failures; BO create + `mmap` of the BO through the fd, fence and PRIME fds |
| 5 | **Unmodified Ubuntu `eglinfo -B` (Mesa 26.0.8) under shimx on QNX** | `OpenGL core profile renderer: virgl (NVIDIA RTX 5000 Ada Generation Laptop GPU/PCIe/SSE2)`, GL 4.2 core, `OpenGL ES 3.2 Mesa 26.0.8-1ubuntu0.3` | `results/05-linux-eglinfo-under-shimx.txt` (+ sha256 of the binaries = the host's), DRM trace `05-eglinfo-drm-trace.txt` |
| 6 | **Stock PyPI moderngl 5.13.0 + glcontext 3.2.0 (sha256 checked) on CPython 3.12 under shimx**, 745k triangles, 4x MSAA, 1280x720, PNG | `virgl (NVIDIA RTX 5000 Ada Generation Laptop GPU/PCIe/SSE2)` | `results/06-moderngl-scene-qnx-shimx.png`; 20000 frames: **2.73 ms/frame** on QNX vs **2.34 ms/frame** for the same script natively on the host's NVIDIA driver (`06-moderngl-host-reference.txt`); image equals the host NVIDIA render within 1 LSB (420 of 2.76 M bytes differ by 1); host GPU busy for 54.5 s of the 54.7 s run, 9.8 W -> 15.3 W (`06-nvidia-smi-during-moderngl.csv`) |
| 7 | Control: the core runtime's own `shimx` (no GPU module) on the same guest | `llvmpipe (LLVM 21.1.8, 256 bits)` | `results/07-control-core-shimx-llvmpipe.txt` |
| 8 | Same programs with QEMU on the Intel Arc iGPU instead | `virgl (Mesa Intel(R) Arc(tm) Graphics (MTL))` | `results/08-intel-arc-comparison.txt`: gles 1080p 2.34-2.40 ms/frame; moderngl 2.90 ms/frame; Intel render engine busy 4.6 s of a 5.0 s run (`/proc/<qemu>/fdinfo`, no root) |

What this is: GPU access by API remoting. The guest has no NVIDIA driver (none exists for QNX
x86_64); QNX's virtio GPU driver sends virgl command streams to QEMU, whose virglrenderer replays
them with the host's OpenGL on the RTX 5000. QNX programs and Linux programs under shimx use that
same QNX driver.

## How shimx reaches the GPU (`shim/sys_gpu.c`, ~230 lines)

QNX's `drm-virtio` is the Linux virtio_gpu DRM driver running as a QNX resource manager. It takes
the Linux DRM request numbers through `devctl()`, except that QNX/BSD put "copy in" in bit 31 and
"copy out" in bit 30 (Linux: write = bit 30, read = bit 31), and it reads/writes the pointers inside
the request structs straight from the caller's memory. A Linux program under shimx lives in the
calling QNX process, so `sys_gpu` only:

- forwards `ioctl` type `'d'` as `devctl(fd, swap30_31(req), arg, size, &ret)`;
- commits the guest buffers the driver will touch (VERSION strings, GETPARAM value, GET_CAPS,
  EXECBUFFER command/BO list, CONTEXT_INIT params), because shimx commits large anonymous maps
  lazily and a driver read of an uncommitted page returns EFAULT instead of faulting;
- converts fds the driver returns (EXECBUFFER fence fd, PRIME, SYNCOBJ) with QNX libdrm's
  `drmGetClientFD(drm_fd, driver_fd, 0)` (dlopen'd on first use); waits for an in-fence itself;
- reports `/dev/dri/card0` and `renderD128` as Linux 226:0 and 226:128 in `stat`/`fstat`/`statx`.
  libdrm's device enumeration then reads a static `/sys/dev/char/226:*` tree in the Linux root
  (`lxroot/build-lxroot.sh`, PCI identity from the guest's `pci-tool -v`: 0000:00:04.0, 1af4:1050).

`mmap(fd, offset)` of buffer objects already worked through shimx's MAP_SHARED path.

The hook into the core runtime is one file and one line in `dispatch.c`; `../build.sh` compiles
`shim/sys_gpu.c` into shimx.

## Bugs found on the way

- **Core runtime, `sys_brk`:** shrinking the heap kept the old pages, so regrowing returned stale
  bytes where Linux gives zeros; glibc's `calloc` trusts sbrk'd memory to be zero. Mesa's shader
  compiler then saw garbage in a freshly `calloc`ed struct and crashed in ~95 % of moderngl runs.
  Fix: `patches/0001-brk-shrink-gives-zero-pages.patch` (3 lines), applied by
  `build-shimx-gpu.sh`. After it, every run passed.
- `drmGetClientFD` takes a third argument (open flags) that is easy to miss; called with two it
  failed with EEXIST depending on what happened to be in `rdx` (Mesa printed "got error from kernel
  - expect bad rendering 38"). Fixed in `sys_gpu.c` and `probe/drmprobe.c`.
- QEMU rewrites a `monolithicFlat` VMDK descriptor on every boot, adding a `parentCID` line; the
  512-byte file then cuts off the extent line and the guest no longer finds its disks. This VM now
  uses the raw `disk-qemu` file.

## Reproduce

Host (Ubuntu 26.04, QEMU 10.2.1, NVIDIA driver 595.112.07, QNX SDP 8.0 in `~/qnx800`):

```
cd ~/src/qnx/portscout/runtime/gpu
host/setup-nvgl.sh                     # NVIDIA GL user-space into $SHIMYARD_VM/../shimx-gpu/nvgl (no sudo)
. $SHIMYARD_VM/../shimx-gpu/nvgl/env.sh && eglinfo -B -p gbm     # -> NVIDIA RTX 5000
# VM: copy of $SHIMYARD_VM/../shimx-rt (disk-qemu, ifs.bin, options) in $SHIMYARD_VM/../shimx-gpu/output, vm.sh = tools/vm.sh
# gfx.img = qnx6 image of $GFX_USR (QNX Screen + virtio-gpu stack for x86_64) + graphics.conf (see "gfx disk" below)
lxroot/fetch-wheels.sh                 # moderngl + glcontext wheels, sha256 pinned
lxroot/build-lxroot.sh                 # Linux root with Ubuntu Mesa 26.0.8 + /sys tree -> lxroot-gpu.img
./build-shimx-gpu.sh                   # build/shimx-gpu (add SRC_REV=<commit> to pin the core source)
source ~/qnx800/qnxsdp-env.sh
qcc -Vgcc_ntox86_64 -O2 -Wall -o build/gles_scene native/gles_scene.c -lEGL -lGLESv2 -lz
qcc -Vgcc_ntox86_64 -O2 -Wall -Iinclude -o build/drmprobe probe/drmprobe.c
V=$SHIMYARD_VM/../shimx-gpu/vm.sh
$V boot && $V screen_up                # GPU=intel $V boot for the Intel Arc
$V put /gpu/ build/gles_scene build/drmprobe; $V put /data/ build/shimx-gpu
```

Guest (`$V ssh '...'`):

```
export LD_LIBRARY_PATH=/gpu/usr/lib:/gpu/usr/lib/dll
/gpu/usr/bin/egl-configs                                           # 2
cd /gpu && ./gles_scene -w 1920 -h 1080 -s 256 -b 6000 -o scene.png # 3
./drmprobe                                                          # 4
cd /data
./shimx-gpu -r /lx /usr/bin/eglinfo -B -p surfaceless               # 5
MESA_SHADER_CACHE_DISABLE=1 PYTHONPATH=/opt/gl/site \
  ./shimx-gpu -r /lx /opt/python/bin/python3 -s /opt/gl/moderngl_scene.py /tmp/moderngl_scene.png 20000   # 6
```

(the PNG of 6 is `/lx/tmp/moderngl_scene.png` on QNX). GPU sampling on the host:
`tools/gpu-sample.sh out.csv -- <command>`. Debug: `SHIMX_GPU_TRACE=1` logs every DRM call;
`SHIMX_DRM_NOFENCE=1` makes Mesa use buffer waits instead of fence fds.

gfx disk: `cp -a $GFX_USR STAGE/`, a `graphics.conf` for the virtio display to
`STAGE/graphics.conf`, `ln -s libwfdcfg-virtio.so STAGE/usr/lib/libwfdcfg.so.0`, then
`mkqnx6fsimg` with `[num_sectors=2097152]` over STAGE -> `$SHIMYARD_VM/../shimx-gpu/gfx.img`.

## Files

| Path | What |
|---|---|
| `shim/sys_gpu.c` | the DRM forwarding module for shimx |
| `build-shimx-gpu.sh`, `patches/` | build shimx + module + core fix from a snapshot of `../src` |
| `native/gles_scene.c` | native QNX GLES2 scene renderer and benchmark (PNG via zlib) |
| `probe/drmprobe.c`, `include/` | Linux-numbered DRM ioctls through devctl; `include/get-drm-headers.sh` copies the Linux uapi DRM headers |
| `lxroot/build-lxroot.sh`, `lxroot/fetch-wheels.sh` | Linux root image: Mesa closure, sysfs tree, wheels |
| `demo/moderngl_scene.py` | the moderngl program (same file runs on the host) |
| `host/setup-nvgl.sh` | host NVIDIA EGL/GBM without installing |
| `tools/vm.sh`, `tools/gpu-sample.sh` | the VM script, host GPU sampler |
