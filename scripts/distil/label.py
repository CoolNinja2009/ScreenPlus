"""Scores data/img with every teacher: data/scores/<teacher>.csv (key, P(adult); -1 unreadable), resumable per teacher, so a
teacher added later scores only that column. Then data/labels.csv (every column) and data/disagree.csv (pictures worth a
hand label: Freepik clean but an explicit detector sure, or Freepik near its threshold). Hand labels go in
data/hand.csv as "key,0|1".

    python label.py [--teachers freepik,falconsai,adamcodd,marqo] [--device cuda]

freepik: the list's own judge, exactly adult-judge.py's score(); the others are explicit-only detectors (common.EXTRAS)."""
import argparse
import csv
import hashlib
import os
import sys
import time
import urllib.request

import numpy as np
from PIL import Image

from common import DATA, EXTRA_HIGH, EXTRAS, IMG, MEAN, SCORES, SIZE, STD, TEACHER_T, read_scores

FREEPIK_URL = ("https://huggingface.co/Cool2009/nsfw-image-detector-onnx/resolve/"
               "d15f76a91137a619c6d8578097a748a0759a02bd/model.onnx")
FREEPIK_SHA = "8cd4ea30f9b38a89110f855d9adc708b25e039ed19a4445cb734d5335280bed2"
NP_MEAN, NP_STD = np.array(MEAN, np.float32), np.array(STD, np.float32)


def open_rgb(path):
    im = Image.open(path)
    im.seek(0)
    return im.convert("RGB")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


class DHash:                                     # not a teacher: groups copies for the split
    batch = 64

    def __call__(self, paths):
        out = []
        for p in paths:
            try:
                g = np.asarray(open_rgb(p).convert("L").resize((9, 8), Image.BILINEAR), np.int16)
                out.append("%016x" % int("".join("1" if b else "0" for b in (g[:, 1:] > g[:, :-1]).flatten()), 2))
            except Exception:
                out.append("-1")
        return out


class Freepik:                                   # adult-judge.py's score(), on the pinned FP32 ONNX
    batch = 1

    def __init__(self, device):
        import onnxruntime as ort
        if device == "cuda":
            import torch  # noqa: F401  (its CUDA/cuDNN DLLs serve onnxruntime-gpu)
            ort.preload_dlls()
        path = os.path.join(DATA, "teacher", "freepik.onnx")
        if not os.path.exists(path) or sha256(path) != FREEPIK_SHA:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            print("downloading the Freepik teacher (358 MB)")
            urllib.request.urlretrieve(FREEPIK_URL, path + ".part")
            if sha256(path + ".part") != FREEPIK_SHA:
                sys.exit("freepik.onnx: SHA-256 mismatch")
            os.replace(path + ".part", path)
        prov = ["CUDAExecutionProvider", "CPUExecutionProvider"] if device == "cuda" else ["CPUExecutionProvider"]
        self.sess = ort.InferenceSession(path, providers=prov)
        print("freepik on", self.sess.get_providers()[0])

    def __call__(self, paths):
        out = []
        for p in paths:
            try:
                im = open_rgb(p).resize((SIZE, SIZE), Image.BICUBIC)
                x = ((np.asarray(im, np.float32) / 255 - NP_MEAN) / NP_STD).transpose(2, 0, 1)[None]
                lg = self.sess.run(None, {"pixel_values": x})[0][0]
                e = np.exp(lg - lg.max())
                out.append("%.6f" % float(1 - e[0] / e.sum()))
            except Exception as ex:
                print(f"{p}: {ex}", file=sys.stderr)
                out.append("-1")
        return out


def nsfw_index(names):
    idx = [i for i, n in enumerate(names) if "nsfw" in str(n).lower()]
    if len(idx) != 1:
        sys.exit(f"can't tell which label is adult: {names}")
    return idx[0]


class Batched:
    batch = 32

    def __call__(self, paths):
        import torch
        ims, ok = [], []
        for p in paths:
            try:
                ims.append(open_rgb(p))
                ok.append(True)
            except Exception:
                ok.append(False)
        probs = iter([])
        if ims:
            with torch.no_grad(), torch.autocast(self.dev, enabled=self.dev == "cuda"):
                probs = iter(self.run(ims).float().softmax(-1)[:, self.idx].cpu().tolist())
        return ["%.6f" % next(probs) if k else "-1" for k in ok]


class HF(Batched):                               # transformers image classifiers
    def __init__(self, repo, device):
        from transformers import AutoImageProcessor, AutoModelForImageClassification
        self.dev = device
        self.proc = AutoImageProcessor.from_pretrained(repo)
        self.m = AutoModelForImageClassification.from_pretrained(repo).eval().to(device)
        lab = self.m.config.id2label
        self.idx = nsfw_index([lab[i] for i in range(len(lab))])

    def run(self, ims):
        x = self.proc(images=ims, return_tensors="pt")["pixel_values"].to(self.dev)
        return self.m(pixel_values=x).logits


class Timm(Batched):
    def __init__(self, name, device):
        import timm
        import torch
        self.dev = device
        self.torch = torch
        self.m = timm.create_model(name, pretrained=True).eval().to(device)
        self.tf = timm.data.create_transform(**timm.data.resolve_data_config({}, model=self.m))
        self.idx = nsfw_index(self.m.pretrained_cfg.get("label_names") or [])

    def run(self, ims):
        return self.m(self.torch.stack([self.tf(i) for i in ims]).to(self.dev))


TEACHERS = {
    "freepik": lambda d: Freepik(d),
    "falconsai": lambda d: HF("Falconsai/nsfw_image_detection", d),
    "adamcodd": lambda d: HF("AdamCodd/vit-base-nsfw-detector", d),
    "marqo": lambda d: Timm("hf-hub:Marqo/nsfw-image-detection-384", d),
}


def score_all(name, make, keys):
    done = read_scores(name)
    todo = [k for k in keys if k not in done]
    print(f"{name}: {len(done)} done, {len(todo)} to score")
    if not todo:
        return
    fn = make()
    t0, n = time.time(), 0
    with open(os.path.join(SCORES, name + ".csv"), "a", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        for i in range(0, len(todo), fn.batch):
            chunk = todo[i:i + fn.batch]
            for k, s in zip(chunk, fn([os.path.join(IMG, k + ".jpg") for k in chunk])):
                w.writerow([k, s])
            f.flush()
            before, n = n, n + len(chunk)
            if n // 200 != before // 200 or n == len(todo):
                print(f"  {name}: {n}/{len(todo)}  {n / (time.time() - t0):.1f}/s", flush=True)
    del fn


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--teachers", default=",".join(TEACHERS))
    ap.add_argument("--device", default=None)
    a = ap.parse_args()
    dev = a.device
    if dev is None:
        try:
            import torch
            dev = "cuda" if torch.cuda.is_available() else "cpu"
        except ImportError:
            dev = "cpu"
    os.makedirs(SCORES, exist_ok=True)
    keys = sorted(f[:-4] for f in os.listdir(IMG) if f.endswith(".jpg") and not f.endswith(".part.jpg"))
    print(f"{len(keys)} pictures, device {dev}")
    score_all("dhash", DHash, keys)
    for name in a.teachers.split(","):
        score_all(name, lambda: TEACHERS[name](dev), keys)

    cols = ["dhash", "freepik", *EXTRAS]
    sc = {c: read_scores(c) for c in cols}
    flagged = dis = 0
    with open(os.path.join(DATA, "labels.csv"), "w", encoding="utf-8", newline="") as f, \
            open(os.path.join(DATA, "disagree.csv"), "w", encoding="utf-8", newline="") as g:
        lw, dw = csv.writer(f), csv.writer(g)
        lw.writerow(["key", *cols])
        dw.writerow(["key", "path", "freepik", *EXTRAS, "why"])
        for k in keys:
            row = [sc[c].get(k, "") for c in cols]
            lw.writerow([k, *row])
            fp = float(row[1]) if row[1] else -1
            ex = [float(v) if v else -1 for v in row[2:]]
            flagged += fp >= TEACHER_T
            why = ("explicit, Freepik clean" if 0 <= fp < TEACHER_T and max(ex) >= EXTRA_HIGH else
                   "near the threshold" if 0.08 <= fp < 0.2 else "")
            if why:
                dw.writerow([k, os.path.join(IMG, k + ".jpg"), *row[1:], why])
                dis += 1
    print(f"labels.csv: {len(keys)} pictures, {flagged} flagged by Freepik; disagree.csv: {dis} worth a look")


if __name__ == "__main__":
    main()
