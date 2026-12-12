"""Compare the YOLOX outputs of two runs (raw tensors bit for bit, detections, timing).
usage: python3 compare.py HOST_DIR QNX_DIR"""
import json, os, sys
import numpy as np

a_dir, b_dir = sys.argv[1], sys.argv[2]
A = json.load(open(os.path.join(a_dir, "detections.json")))
B = json.load(open(os.path.join(b_dir, "detections.json")))
print(f"{'image':12} {'bit-identical':14} {'max |diff|':>11} {'same dets':>9} {A['system']+' ms':>9} {B['system']+' ms':>9}")
allsame = True
for img in A["images"]:
    x = np.load(os.path.join(a_dir, img + ".out.npy")); y = np.load(os.path.join(b_dir, img + ".out.npy"))
    same_bits = x.shape == y.shape and x.tobytes() == y.tobytes()
    diff = float(np.max(np.abs(x.astype(np.float64) - y.astype(np.float64))))
    same_dets = A["images"][img]["detections"] == B["images"][img]["detections"]
    allsame &= same_bits and same_dets
    print(f"{img:12} {str(same_bits):14} {diff:11.3g} {str(same_dets):>9} {A['images'][img]['infer_ms_median']:9.2f} {B['images'][img]['infer_ms_median']:9.2f}")
print("onnxruntime", A["onnxruntime"], "/", B["onnxruntime"], "| numpy", A["numpy"], "/", B["numpy"],
      "| model load ms", A["model_load_ms"], "/", B["model_load_ms"])
print("RESULT:", "outputs bit-identical, detections identical" if allsame else "outputs differ (see max |diff|)")
