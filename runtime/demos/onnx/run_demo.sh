#!/bin/bash
# YOLOX-nano with the official onnxruntime manylinux wheel: Linux host vs QNX 8.0 under shimx.
# Downloads go to a fresh WORK dir and are checked against pinned SHA-256s (and PyPI's JSON API
# for the wheels). Results land in results/.  Needs: the shimx VM up ($SHIMYARD_VM/../shimx-rt/vm.sh boot)
# with /lx holding the CPython 3.12 root (see runtime/README.md), and build/shimx copied to /data/rt.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=${WORK:-$(mktemp -d /tmp/shimx-onnx.XXXXXX)}
PYREL=20261211
PYTAR=cpython-3.12.16+$PYREL-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz
declare -A SHA=(
  [$PYTAR]=cd332a11067f6b347839bc5f88a350b0bc00437a1e1db7629d66e03a7d4fba56
  [onnxruntime-1.32.0-cp312-cp312-manylinux_2_28_x86_64.whl]=99e1074c4b2197accd5073052a465361be17b89c093b8ffb6e6bd8f986c52df8
  [numpy-2.5.5-cp312-cp312-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl]=704d819265e5d1064d932968e9ee85fff2103ccc78c05b878c06943ba27b8507
  [pillow-13.0.0-cp312-cp312-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl]=42d63be3af4f9b951b199b0a9d23365d37ab14687e6d77b74940432c8515c4ca
  [yolox_nano.onnx]=c789161ed43c8269fcd4e67c67eeeb4e80c622da2eb296a20bc6007bd18a0b7d
  [dog.jpg]=5a9522051c3cec2bbd2f6323fccba32e8fbf3ddcc2b3e2fd46b04c720bc6f866
  [bus.jpg]=c02019c4979c191eb739ddd944445ef408dad5679acab6fd520ef9d434bfbc63
  [zidane.jpg]=16d73869e3267a7d4ed00de8e860833bd1657c1b252e94c0c348277adc7b6edb
)
declare -A URL=(
  [$PYTAR]=https://github.com/astral-sh/python-build-standalone/releases/download/$PYREL/$PYTAR
  [yolox_nano.onnx]=https://github.com/Megvii-BaseDetection/YOLOX/releases/download/0.1.1rc0/yolox_nano.onnx
  [dog.jpg]=https://raw.githubusercontent.com/Megvii-BaseDetection/YOLOX/main/assets/dog.jpg
  [bus.jpg]=https://raw.githubusercontent.com/ultralytics/ultralytics/main/ultralytics/assets/bus.jpg
  [zidane.jpg]=https://raw.githubusercontent.com/ultralytics/ultralytics/main/ultralytics/assets/zidane.jpg
)
mkdir -p "$WORK/dl" "$HERE/results"
cd "$WORK/dl"
for f in "${!URL[@]}"; do [ -f "$f" ] || curl -sSfL -o "$f" "${URL[$f]}"; done
[ -d "$WORK/py" ] || { mkdir -p "$WORK/py"; tar -xzf "$PYTAR" -C "$WORK/py"; }
PY=$WORK/py/python/bin/python3
ls onnxruntime-*.whl >/dev/null 2>&1 || "$PY" -m pip download onnxruntime==1.32.0 numpy==2.5.5 pillow==13.0.0 --only-binary=:all: --no-deps -d .
for f in "${!SHA[@]}"; do echo "${SHA[$f]}  $f"; done | sha256sum -c - | tee "$HERE/results/sha256-check.txt"
for w in *.whl; do   # the wheels also against PyPI's own record
  n=${w%%-*}; v=$(echo "$w" | cut -d- -f2)
  curl -s "https://pypi.org/pypi/$n/$v/json" | "$PY" -I -c "import json,sys; d=json.load(sys.stdin); print(next(u['digests']['sha256'] for u in d['urls'] if u['filename']=='$w'), '$w', 'pypi')"
done | tee -a "$HERE/results/sha256-check.txt"
[ -d "$WORK/site" ] || "$PY" -m pip install --no-deps --no-index --target "$WORK/site" ./*.whl
mkdir -p "$WORK/stage" && cp yolox_nano.onnx dog.jpg bus.jpg zidane.jpg "$HERE/yolox_demo.py" "$WORK/stage/"

echo "== Linux host (2 CPUs, taskset 0,1)"
(cd "$WORK" && PYTHONPATH=$WORK/site taskset -c 0,1 "$PY" -s stage/yolox_demo.py stage/yolox_nano.onnx "$HERE/results/host" linux-host stage/dog.jpg stage/bus.jpg stage/zidane.jpg) | tee "$HERE/results/host.txt"

echo "== QNX 8.0 guest under shimx"
K="-p 2291 -i $SHIMYARD_KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR"
tar -C "$WORK" -cf - site stage | ssh $K root@127.0.0.1 'mkdir -p /lx/opt/onnx && cd /lx/opt/onnx && tar -xf -'
ssh $K root@127.0.0.1 'cd /data/rt && PYTHONPATH=/opt/onnx/site ./shimx -r /lx /opt/python/bin/python3 -s /opt/onnx/stage/yolox_demo.py /opt/onnx/stage/yolox_nano.onnx /tmp/onnx-qnx qnx-shimx /opt/onnx/stage/dog.jpg /opt/onnx/stage/bus.jpg /opt/onnx/stage/zidane.jpg 2>&1' | tee "$HERE/results/qnx.txt"
mkdir -p "$HERE/results/qnx"
ssh $K root@127.0.0.1 'cd /lx/tmp/onnx-qnx && tar -cf - .' | tar -C "$HERE/results/qnx" -xf -

echo "== comparison"
PYTHONPATH=$WORK/site "$PY" -s "$HERE/compare.py" "$HERE/results/host" "$HERE/results/qnx" | tee "$HERE/results/compare.txt"
