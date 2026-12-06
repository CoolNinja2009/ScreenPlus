"""The best student to ONNX with the teacher's exact I/O, so depth_infer.c's adult_score runs it unchanged: input
"pixel_values" 1x3x448x448, output "logits" 1x4 = [neutral, not neutral, -30, -30] (score = 1 - softmax[0] gives the
student's own probability). Writes out/adult-student.onnx (FP32) and -fp16.onnx (FP32 in/out), checks ONNX Runtime
against PyTorch on 50 val pictures, times both on the CPU, prints sizes, SHA-256 and the threshold.

    python export.py [runs/efficientnet_b2/best.pt]"""
import hashlib
import os
import sys
import time

import numpy as np
import onnx
import onnxruntime as ort
import timm
import torch
from PIL import Image

from common import HERE, MEAN, SIZE, STD, load_rows


class Wrap(torch.nn.Module):
    def __init__(self, m):
        super().__init__()
        self.m = m

    def forward(self, x):
        z = self.m(x)
        pad = z[:, :1] * 0 - 30.0
        return torch.cat([z, pad, pad], 1)


def prep(path):
    im = Image.open(path)
    im.seek(0)
    im = im.convert("RGB").resize((SIZE, SIZE), Image.BICUBIC)
    x = (np.asarray(im, np.float32) / 255 - np.array(MEAN, np.float32)) / np.array(STD, np.float32)
    return x.transpose(2, 0, 1)[None].astype(np.float32)


def score(lg):
    lg = np.asarray(lg, np.float64).reshape(-1)
    e = np.exp(lg - lg.max())
    return 1 - e[0] / e.sum()


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def main():
    ckp = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "runs", "efficientnet_b2", "best.pt")
    ck = torch.load(ckp, map_location="cpu", weights_only=False)
    m = timm.create_model(ck["model_name"], pretrained=False, num_classes=2, exportable=True)
    m.load_state_dict(ck["state"])
    w = Wrap(m).eval()
    out = os.path.join(HERE, "out")
    os.makedirs(out, exist_ok=True)
    f32, f16 = os.path.join(out, "adult-student.onnx"), os.path.join(out, "adult-student-fp16.onnx")

    torch.onnx.export(w, torch.zeros(1, 3, SIZE, SIZE), f32, input_names=["pixel_values"], output_names=["logits"],
                      opset_version=17, dynamo=False)
    onnx.checker.check_model(onnx.load(f32))
    from onnxconverter_common import float16
    onnx.save(float16.convert_float_to_float16(onnx.load(f32), keep_io_types=True), f16)

    val = [r for r in load_rows() if r["val"]][:50]
    sess = {p: ort.InferenceSession(p, providers=["CPUExecutionProvider"]) for p in (f32, f16)}
    diff = {p: 0.0 for p in sess}
    with torch.no_grad():
        for r in val:
            x = prep(r["path"])
            ref = score(w(torch.from_numpy(x)).numpy())
            for p, s in sess.items():
                diff[p] = max(diff[p], abs(ref - score(s.run(None, {"pixel_values": x})[0])))
    x = np.zeros((1, 3, SIZE, SIZE), np.float32)
    for p, s in sess.items():
        s.run(None, {"pixel_values": x})
        t0 = time.perf_counter()
        for _ in range(20):
            s.run(None, {"pixel_values": x})
        ms = (time.perf_counter() - t0) / 20 * 1000
        print(f"{os.path.basename(p)}: {os.path.getsize(p):,} bytes  sha256 {sha256(p)}")
        print(f"  max score diff vs PyTorch on {len(val)} val pictures: {diff[p]:.6f}   CPU {ms:.1f} ms/picture")
    mt = ck["metrics"]
    print(f"threshold {ck['threshold']:.4f} (epoch {ck['epoch'] + 1}: 99% recall, fp {mt['fp99']:.4f}, "
          f"{mt['n_flag']} flagged / {mt['n_clean']} clean in val)")
    print(f"app.h: #define ADULT_THRESHOLD {ck['threshold']:.4f}f")


if __name__ == "__main__":
    main()
