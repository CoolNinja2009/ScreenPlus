"""The Store adult filter's verdict list (adult_filter.c reads it): judges the previews `screenplus --store-crawl`
listed that the current list doesn't know yet, with Freepik's nsfw_image_detector (EVA-02, MIT; the FP32 ONNX export
on huggingface.co/Cool2009/nsfw-image-detector-onnx; int8 moved some scores by 0.65), and writes the merged list.

    adult-judge.py <crawl.tsv> <model.onnx> <old adult.bin or -> <overrides.txt> <new adult.bin>

Score = 1 - P(neutral) (Freepik's "low or worse"); at or above THRESHOLD a card is adult. A card keeps its first
verdict; overrides.txt ("<key hex> clean|adult", # comments) wins over both.
File: "SPAL", u32 version 1, u32 count, then count x (u32 key, u8 verdict 1 clean / 2 adult, u8 score * 255, u16 0),
sorted by key, little-endian."""
import os
import struct
import sys

import numpy as np
import onnxruntime as ort
from PIL import Image

THRESHOLD = 0.12          # EVA-02's own (depth.c k_adultModels holds each app model's): safe art < 0.04, suggestive from 0.14
MEAN = np.array([0.48145466, 0.4578275, 0.40821073], np.float32)
STD = np.array([0.26862954, 0.26130258, 0.27577711], np.float32)
CLEAN, ADULT = 1, 2


def read_list(path):
    out = {}
    if path == "-" or not os.path.exists(path):
        return out
    data = open(path, "rb").read()
    if data[:4] != b"SPAL" or struct.unpack_from("<I", data, 4)[0] != 1:
        print(f"{path}: not a list, starting again", file=sys.stderr)
        return out
    n = struct.unpack_from("<I", data, 8)[0]
    for i in range(n):
        key, verdict, score, _ = struct.unpack_from("<IBBH", data, 12 + i * 8)
        out[key] = (verdict, score)
    return out


def score(sess, path):
    im = Image.open(path)
    im.seek(0)
    im = im.convert("RGB").resize((448, 448), Image.BICUBIC)      # the model's timm config: squash, bicubic
    x = ((np.asarray(im, np.float32) / 255 - MEAN) / STD).transpose(2, 0, 1)[None]
    lg = sess.run(None, {"pixel_values": x})[0][0]
    p = np.exp(lg - lg.max())
    return float(1 - p[0] / p.sum())


def main():
    tsv, model, old, overrides, dest = sys.argv[1:6]
    verdicts = read_list(old)
    sess = ort.InferenceSession(model, providers=["CPUExecutionProvider"])
    new = flagged = failed = 0
    for line in open(tsv, encoding="utf-8"):
        parts = line.rstrip("\n").split("\t")
        if len(parts) < 3:
            continue
        key = int(parts[0], 16)
        if key in verdicts:
            continue
        try:
            s = score(sess, parts[2])
        except Exception as e:                                   # unreadable: left for the next crawl
            print(f"{parts[2]}: {e}", file=sys.stderr)
            failed += 1
            continue
        v = ADULT if s >= THRESHOLD else CLEAN
        verdicts[key] = (v, min(255, round(s * 255)))
        new += 1
        flagged += v == ADULT
    for line in open(overrides, encoding="utf-8"):
        line = line.split("#")[0].split()
        if len(line) >= 2 and line[1] in ("clean", "adult"):
            key = int(line[0], 16)
            verdicts[key] = (CLEAN if line[1] == "clean" else ADULT, verdicts.get(key, (0, 0))[1])
    keys = sorted(verdicts)
    with open(dest + ".part", "wb") as f:
        f.write(b"SPAL" + struct.pack("<II", 1, len(keys)))
        for k in keys:
            f.write(struct.pack("<IBBH", k, verdicts[k][0], verdicts[k][1], 0))
    os.replace(dest + ".part", dest)
    print(f"adult list: {len(keys)} cards ({new} new, {flagged} of them adult, {failed} unreadable)")


main()
