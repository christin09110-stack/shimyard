# runtime/gpu: Linux GPU programs on QNX 8.0, drawing on a real NVIDIA GPU

A QNX 8.0 guest gets the host's NVIDIA RTX 5000 through QEMU's `virtio-vga-gl` (virgl): the guest's
OpenGL commands are executed by the host GPU. QNX 8.0 has the matching pieces (Screen and the
`drm-virtio` driver, the Linux virtio_gpu DRM driver running as a QNX resource manager). On top of
that, `shim/sys_gpu.c` lets an unmodified Linux program under shimx open `/dev/dri/renderD128` and
talk DRM to QNX's `drm-virtio`, so Ubuntu's own Mesa 26 drives the GPU from inside the QNX process.

## Results (all in `results/`)

| What | Result | File |
| --- | --- | --- |
| Native QNX GLES2 scene, 1920x1080, 256 ray-march steps, 6000 frames | 3.55 ms/frame (281.5 fps) on `virgl (NVIDIA RTX 5000 Ada Generation Laptop GPU)`; frame read back to PNG | `03-qnx-gles-bench-1080p.txt`, `03-qnx-gles-scene-1080p-nvidia.png` |
| Host GPU while that bench ran (nvidia-smi every 500 ms) | utilisation 0% -> 100%, power 9.2 W -> 16.6 W, back to 0% when it ends | `03-nvidia-smi-during-bench.csv` |
| Ubuntu's `eglinfo` (mesa-utils, Mesa 26.0.8 libraries copied unchanged, SHA-256 listed) under shimx | `OpenGL core profile renderer: virgl (NVIDIA RTX 5000 Ada Generation Laptop GPU/PCIe/SSE2)`, OpenGL 4.2 core, OpenGL ES 3.2 | `05-linux-eglinfo-under-shimx.txt` |
| Stock PyPI **moderngl 5.13.0** + glcontext on CPython 3.12 under shimx: 182 instanced tori (745,472 triangles), 4x MSAA, 1280x720, 20,000 frames | **2.73 ms/frame (365.8 fps)**; the same script natively on the host's NVIDIA driver: 2.34 ms/frame | `06-moderngl-under-shimx.txt`, `06-moderngl-host-reference.txt` |
| moderngl output vs the host's NVIDIA output | 420 of 2,765,520 bytes differ, by at most 1 (mean 0.0002) | `06-moderngl-host-reference.txt`, `06-moderngl-scene-qnx-shimx.png` |
| Host GPU during the moderngl run | >50% busy in 109 of 124 samples, 9.8 W idle -> 15.3 W peak | `06-nvidia-smi-during-moderngl.csv` |
| Linux DRM ioctls through `devctl` on QNX's drm-virtio | driver `virtio_gpu` 0.1.0 answers VERSION, GET_CAP and every VIRTGPU_GETPARAM with Linux request numbers | `04-drmprobe.txt` |

## How it works

- **DRM ioctls.** drm-virtio takes Linux DRM request numbers through `devctl()`, with the QNX/BSD
  direction bits (QNX IOC_IN is bit 31, Linux _IOC_WRITE is bit 30). `sys_gpu.c` swaps the two bits
  and forwards each ioctl as a `devctl` on the same `/dev/dri` node; structure layouts are the
  kernel's fixed-width uapi ones, identical on both sides. Nested buffers are committed first, and
  file descriptors the driver hands back (fences, prime) become the program's own through QNX
  libdrm's `drmGetClientFD()`.
- **What Mesa looks for.** `stat()` of a `/dev/dri` node reports Linux's DRM major 226 and the
  node's minor, and the `/sys/dev/char/226:N` tree that libdrm then reads is a static tree in the
  Linux root, so Mesa's loader finds the virtio-gpu device and picks virgl.
- **The Linux root** (`lxroot/build-lxroot.sh`): Ubuntu's Mesa 26 (`libEGL`, `libgallium`, the DRI
  loader, `libdrm`) and the moderngl wheels (`lxroot/fetch-wheels.sh`, SHA-256 pinned against
  PyPI), packed into a qnx6 image mounted as `/lx`.
- **Host side** (`host/nvgl-env.sh.example`): QEMU's EGL renderer on the NVIDIA render node, from
  the user-extracted NVIDIA GL libraries (no system install).

## Files

| file | what |
| --- | --- |
| `shim/sys_gpu.c` | the DRM forwarding module, compiled into shimx by `../build.sh` |
| `probe/drmprobe.c` | raw DRM/virtgpu ioctls through devctl (needs `include/get-drm-headers.sh` first) |
| `native/gles_scene.c` | the native QNX GLES2 scene and benchmark |
| `demo/moderngl_scene.py` | the moderngl program (nothing QNX-specific; runs the same on Linux) |
| `lxroot/` | Linux root builder and wheel fetcher |
| `tools/gpu-sample.sh` | samples nvidia-smi around a command and prints a one-line summary |
| `build-shimx-gpu.sh` | builds `build/shimx-gpu` (shimx + sys_gpu.c) from a snapshot of `../src` |
| `include/` | `sys/ioccom.h` for QNX; `get-drm-headers.sh` copies the Linux uapi DRM headers |
