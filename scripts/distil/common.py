"""Shared by label.py, train.py and export.py: paths, the teacher's input contract, the combined target, the split.

Target per picture: Freepik's EVA-02 score (1 - P(neutral), the list's own judge, which also counts suggestive art), raised
to at least 0.5 when both RAISERS (explicit-only detectors) are sure (>= EXTRA_HIGH). A hand label (data/hand.csv
"key,0|1", or scripts/adult-overrides.txt) replaces it. Split: 10% val by the picture's dHash, so copies of one picture on
several sites land on the same side and the split stays put as data grows."""
import csv
import hashlib
import os

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "data")
IMG = os.path.join(DATA, "img")
SCORES = os.path.join(DATA, "scores")
OVERRIDES = os.path.join(HERE, "..", "adult-overrides.txt")

SIZE = 448                                                   # depth_infer.c ADULT_IN: squash, bicubic
MEAN = (0.48145466, 0.4578275, 0.40821073)
STD = (0.26862954, 0.26130258, 0.27577711)
TEACHER_T = 0.12                                             # adult-judge.py THRESHOLD
EXTRA_HIGH = 0.9
EXTRAS = ("falconsai", "adamcodd", "marqo")
RAISERS = ("falconsai", "adamcodd")
W_FLAGGED, W_HAND = 3.0, 5.0


def read_scores(name):
    out = {}
    path = os.path.join(SCORES, name + ".csv")
    if os.path.exists(path):
        for row in csv.reader(open(path, encoding="utf-8")):
            if len(row) == 2:
                out[row[0]] = row[1]
    return out


def hand_labels():
    out = {}
    if os.path.exists(OVERRIDES):
        for line in open(OVERRIDES, encoding="utf-8"):
            p = line.split("#")[0].split()
            if len(p) >= 2 and p[1] in ("clean", "adult"):
                out["%08x" % int(p[0], 16)] = 1 if p[1] == "adult" else 0
    hand = os.path.join(DATA, "hand.csv")
    if os.path.exists(hand):
        for row in csv.reader(open(hand, encoding="utf-8")):
            if len(row) >= 2 and row[1].strip() in ("0", "1"):
                out["%08x" % int(row[0], 16)] = int(row[1])
    return out


def is_val(dh):
    return int(hashlib.md5(("0:" + dh).encode()).hexdigest(), 16) % 10 == 0


def load_rows():
    """Every picture with a teacher score: dict(key, path, target, weight, hand, val, extras)."""
    fp = read_scores("freepik")
    dh = read_scores("dhash")
    extras = {n: read_scores(n) for n in EXTRAS}
    hand = hand_labels()
    rows = []
    for key, s in fp.items():
        s = float(s)
        path = os.path.join(IMG, key + ".jpg")
        if s < 0 or key not in dh or not os.path.exists(path):
            continue
        ex = {n: float(extras[n][key]) for n in EXTRAS if key in extras[n] and float(extras[n][key]) >= 0}
        t = s
        if all(ex.get(n, 0) >= EXTRA_HIGH for n in RAISERS):   # Marqo flags most anime art: never a raiser
            t = max(t, 0.5)
        h = hand.get(key)
        if h is not None:
            t, w = float(h), W_HAND
        else:
            w = W_FLAGGED if t >= TEACHER_T else 1.0
        rows.append(dict(key=key, path=path, target=t, weight=w, hand=h, val=is_val(dh[key]), extras=ex, freepik=s))
    rows.sort(key=lambda r: r["key"])
    return rows
