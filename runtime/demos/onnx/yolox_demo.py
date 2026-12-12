"""YOLOX-nano object detection with the official onnxruntime wheel.

Runs unchanged on Linux and, under shimx, on QNX 8.0. Writes, per image, the raw network
output (<name>.out.npy) and the detections (detections.json), plus timings.

usage: python3 yolox_demo.py MODEL OUTDIR LABEL IMAGE...
"""
import json, os, platform, sys, time
import numpy as np
import onnxruntime as ort
from PIL import Image

COCO = ("person bicycle car motorcycle airplane bus train truck boat traffic_light fire_hydrant "
        "stop_sign parking_meter bench bird cat dog horse sheep cow elephant bear zebra giraffe "
        "backpack umbrella handbag tie suitcase frisbee skis snowboard sports_ball kite "
        "baseball_bat baseball_glove skateboard surfboard tennis_racket bottle wine_glass cup fork "
        "knife spoon bowl banana apple sandwich orange broccoli carrot hot_dog pizza donut cake "
        "chair couch potted_plant bed dining_table toilet tv laptop mouse remote keyboard "
        "cell_phone microwave oven toaster sink refrigerator book clock vase scissors teddy_bear "
        "hair_drier toothbrush").split()
SIZE = 416
RUNS = 20


def preprocess(path):
    """YOLOX preproc: BGR, keep aspect, pad with 114 to SIZE x SIZE, CHW float32 (no normalisation)."""
    img = np.asarray(Image.open(path).convert("RGB"))[:, :, ::-1]
    h, w = img.shape[:2]
    r = min(SIZE / h, SIZE / w)
    nh, nw = int(h * r), int(w * r)
    resized = np.asarray(Image.fromarray(img[:, :, ::-1]).resize((nw, nh), Image.BILINEAR))[:, :, ::-1]
    canvas = np.full((SIZE, SIZE, 3), 114, dtype=np.uint8)
    canvas[:nh, :nw] = resized
    return np.ascontiguousarray(canvas.transpose(2, 0, 1)[None].astype(np.float32)), r


def decode(out):
    grids, strides = [], []
    for s in (8, 16, 32):
        g = SIZE // s
        yv, xv = np.meshgrid(np.arange(g), np.arange(g), indexing="ij")
        grids.append(np.stack((xv, yv), 2).reshape(-1, 2))
        strides.append(np.full((g * g, 1), s))
    grids = np.concatenate(grids).astype(np.float32)
    strides = np.concatenate(strides).astype(np.float32)
    o = out.copy()
    o[:, :2] = (o[:, :2] + grids) * strides
    o[:, 2:4] = np.exp(o[:, 2:4]) * strides
    return o


def nms(boxes, scores, thr):
    order = scores.argsort()[::-1]
    keep = []
    while order.size:
        i = order[0]
        keep.append(i)
        xx1 = np.maximum(boxes[i, 0], boxes[order[1:], 0]); yy1 = np.maximum(boxes[i, 1], boxes[order[1:], 1])
        xx2 = np.minimum(boxes[i, 2], boxes[order[1:], 2]); yy2 = np.minimum(boxes[i, 3], boxes[order[1:], 3])
        inter = np.maximum(0, xx2 - xx1) * np.maximum(0, yy2 - yy1)
        area = lambda b: (b[..., 2] - b[..., 0]) * (b[..., 3] - b[..., 1])
        iou = inter / (area(boxes[i]) + area(boxes[order[1:]]) - inter)
        order = order[1:][iou <= thr]
    return keep


def detect(out, ratio, score_thr=0.3, nms_thr=0.45):
    o = decode(out[0])
    xy, wh = o[:, :2], o[:, 2:4]
    boxes = np.concatenate((xy - wh / 2, xy + wh / 2), 1) / ratio
    scores = o[:, 4:5] * o[:, 5:]
    cls = scores.argmax(1)
    best = scores[np.arange(len(cls)), cls]
    dets = []
    for c in np.unique(cls[best > score_thr]):
        idx = np.where((cls == c) & (best > score_thr))[0]
        for k in nms(boxes[idx], best[idx], nms_thr):
            i = idx[k]
            dets.append({"label": COCO[c], "score": round(float(best[i]), 4),
                         "box": [round(float(v), 1) for v in boxes[i]]})
    return sorted(dets, key=lambda d: -d["score"])


def main():
    model, outdir, label, images = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:]
    os.makedirs(outdir, exist_ok=True)
    so = ort.SessionOptions()
    so.intra_op_num_threads = 2          # same on both systems (the QNX guest has 2 CPUs)
    so.inter_op_num_threads = 1
    t0 = time.perf_counter()
    sess = ort.InferenceSession(model, so, providers=["CPUExecutionProvider"])
    load_ms = (time.perf_counter() - t0) * 1e3
    name = sess.get_inputs()[0].name
    report = {"system": label, "uname": " ".join(os.uname()), "python": platform.python_version(),
              "onnxruntime": ort.__version__, "numpy": np.__version__, "model_load_ms": round(load_ms, 1),
              "intra_op_threads": 2, "images": {}}
    for path in images:
        x, ratio = preprocess(path)
        out = sess.run(None, {name: x})[0]
        times = []
        for _ in range(RUNS):
            t = time.perf_counter(); sess.run(None, {name: x}); times.append((time.perf_counter() - t) * 1e3)
        base = os.path.basename(path)
        np.save(os.path.join(outdir, base + ".out.npy"), out)
        dets = detect(out, ratio)
        report["images"][base] = {"input_shape": list(x.shape), "output_shape": list(out.shape),
                                  "infer_ms_median": round(sorted(times)[RUNS // 2], 2),
                                  "infer_ms_min": round(min(times), 2), "detections": dets}
        print(f"{label}: {base}: {len(dets)} objects, median {sorted(times)[RUNS // 2]:.1f} ms:",
              ", ".join(f"{d['label']} {d['score']:.2f}" for d in dets), flush=True)
    with open(os.path.join(outdir, "detections.json"), "w") as f:
        json.dump(report, f, indent=1)


if __name__ == "__main__":
    main()
