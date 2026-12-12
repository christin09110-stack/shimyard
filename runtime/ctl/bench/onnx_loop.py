"""onnx_loop.py MODEL IMAGE [SECS]: run YOLOX-nano inference flat out with the official onnxruntime
wheel (default intra-op threads = all CPUs) and print frames/s every 2 s, so a harness that kills the
process still has the rate. Uses the core demo's own preprocessing (yolox_demo.py next to it)."""
import sys, time
sys.path.insert(0, "/opt/onnx/stage")
import onnxruntime as ort
from yolox_demo import preprocess

model, image = sys.argv[1], sys.argv[2]
secs = float(sys.argv[3]) if len(sys.argv) > 3 else 1e9
sess = ort.InferenceSession(model, providers=["CPUExecutionProvider"])
x, _ = preprocess(image)
name = sess.get_inputs()[0].name
sess.run(None, {name: x})  # warm-up
t0 = last = time.monotonic(); n = n_last = 0
while True:
    sess.run(None, {name: x}); n += 1
    t = time.monotonic()
    if t - last >= 2.0:
        print(f"onnx: {(n - n_last) / (t - last):.1f} frames/s (last 2 s), {n / (t - t0):.1f} frames/s since start, {n} frames", flush=True)
        last, n_last = t, n
    if t - t0 >= secs:
        break
