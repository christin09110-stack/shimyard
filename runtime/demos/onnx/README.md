# ONNX Runtime + YOLOX on QNX 8.0 through shimx

The official, unmodified `onnxruntime` manylinux x86_64 wheel from PyPI runs YOLOX-nano under
CPython 3.12 on QNX 8.0, as a Linux program inside shimx. Its raw network outputs are
bit-identical to the same wheel on the Linux host.

```
image        bit-identical   max |diff| same dets linux-host ms qnx-shimx ms
dog.jpg      True                     0      True      9.83     10.30
bus.jpg      True                     0      True     10.18     10.30
zidane.jpg   True                     0      True     10.16     10.26
onnxruntime 1.32.0 / 1.32.0 | numpy 2.5.5 / 2.5.5 | model load ms 37.7 / 26.4
RESULT: outputs bit-identical, detections identical
```
(`results/compare.txt`; times are the median of 20 runs at 416x416, 2 intra-op threads on both:
Linux on the bare-metal host pinned to 2 cores with `taskset -c 0,1`, QNX in a 2-vCPU KVM guest
on the same machine, an Intel Core Ultra 7 155H.)

Detections (both systems, `results/*/detections.json`): dog.jpg: dog 0.83, car 0.81, bicycle 0.81,
cat 0.38; bus.jpg: bus 0.92, person 0.85, 0.81, 0.68; zidane.jpg: person 0.84, 0.83, tie 0.51, 0.35.
The raw output tensors (1x3549x85 float32) have the same SHA-256 on both systems
(`results/output-sha256.txt`).

## Inputs (all pinned by SHA-256, checked by `run_demo.sh`, results in `results/sha256-check.txt`)

| File | Source | SHA-256 |
| --- | --- | --- |
| onnxruntime-1.32.0-cp312-cp312-manylinux_2_28_x86_64.whl | PyPI (hash also checked against PyPI's JSON API) | 99e1074c4b2197accd5073052a465361be17b89c093b8ffb6e6bd8f986c52df8 |
| numpy-2.5.5-cp312-cp312-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl | PyPI | 704d819265e5d1064d932968e9ee85fff2103ccc78c05b878c06943ba27b8507 |
| pillow-13.0.0-cp312-cp312-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl | PyPI | 42d63be3af4f9b951b199b0a9d23365d37ab14687e6d77b74940432c8515c4ca |
| yolox_nano.onnx | https://github.com/Megvii-BaseDetection/YOLOX/releases/download/0.1.1rc0/yolox_nano.onnx (official export) | c789161ed43c8269fcd4e67c67eeeb4e80c622da2eb296a20bc6007bd18a0b7d |
| dog.jpg | https://raw.githubusercontent.com/Megvii-BaseDetection/YOLOX/main/assets/dog.jpg | 5a9522051c3cec2bbd2f6323fccba32e8fbf3ddcc2b3e2fd46b04c720bc6f866 |
| bus.jpg | https://raw.githubusercontent.com/ultralytics/ultralytics/main/ultralytics/assets/bus.jpg | c02019c4979c191eb739ddd944445ef408dad5679acab6fd520ef9d434bfbc63 |
| zidane.jpg | https://raw.githubusercontent.com/ultralytics/ultralytics/main/ultralytics/assets/zidane.jpg | 16d73869e3267a7d4ed00de8e860833bd1657c1b252e94c0c348277adc7b6edb |
| CPython 3.12.16 (python-build-standalone 20261211, glibc, install_only_stripped) | https://github.com/astral-sh/python-build-standalone/releases | cd332a11067f6b347839bc5f88a350b0bc00437a1e1db7629d66e03a7d4fba56 |

The wheels are installed with `pip install --no-deps --no-index --target` from the verified files
only; no file of theirs is changed. The Linux root on the guest (`/lx`) also holds Ubuntu's
ld-linux, libc, libm, libpthread, libdl, libutil, librt, libz, libstdc++ and libgcc_s (the
system libraries manylinux wheels expect).

## Files

- `yolox_demo.py` - preprocessing (YOLOX letterbox, BGR, 416x416), inference, decoding + NMS, timings
- `compare.py` - raw tensors bit for bit, detections, timings
- `run_demo.sh` - download + verify, run on the host and on QNX, fetch, compare (`WORK=dir` to reuse downloads)
- `results/` - host.txt, qnx.txt, compare.txt, detections.json for each system, sha256 checks

## What shimx had to provide for this

ONNX Runtime's thread pool (clone + futex), the dynamic loader and dlopen of 30+ shared objects
(patched as they are mapped), numpy's OpenBLAS, Pillow's JPEG decoder, `/proc/cpuinfo` and
`/sys/devices/system/cpu/{possible,present,online}` (generated from CPUID and the QNX system page,
so ORT's cpuinfo picks the same AVX2 kernels as on Linux), and lazy memory commit.
