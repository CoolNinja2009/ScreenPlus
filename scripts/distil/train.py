"""Trains the student on common.load_rows()'s combined targets. Same contract as the teacher: 1x3x448x448 "pixel_values",
CLIP mean/std, squash bicubic; score = P(not neutral). Loss: soft-label BCE on the two-class logit margin, flagged
pictures x3, hand labels x5. EMA weights are the ones evaluated and saved.

Each epoch prints val recall/FP at the teacher's 0.12, the threshold giving >= 99% recall on flagged pictures and the FP
rate there (best checkpoint = lowest), and the same threshold on hand labels. runs/<model>/best.pt, last.pt (--resume).

    python train.py [--model efficientnet_b2] [--epochs 40] [--bs 32] [--lr 4e-4] [--resume]"""
import argparse
import math
import os
import time

import numpy as np
import timm
import torch
import torch.nn.functional as F
from PIL import Image
from torch.utils.data import DataLoader, Dataset
from torchvision import transforms as T

from common import EXTRAS, HERE, MEAN, SIZE, STD, TEACHER_T, load_rows

MIN_FLAGGED = 500


def val_tf():
    return T.Compose([T.Resize((SIZE, SIZE), interpolation=T.InterpolationMode.BICUBIC), T.ToTensor(), T.Normalize(MEAN, STD)])


def train_tf():
    return T.Compose([
        T.RandomResizedCrop(SIZE, scale=(0.7, 1.0), interpolation=T.InterpolationMode.BICUBIC),
        T.RandomHorizontalFlip(),
        T.ColorJitter(0.15, 0.15, 0.15, 0.02),
        T.ToTensor(), T.Normalize(MEAN, STD)])


class Pics(Dataset):
    def __init__(self, rows, tf):
        self.rows, self.tf = rows, tf

    def __len__(self):
        return len(self.rows)

    def __getitem__(self, i):
        r = self.rows[i]
        im = Image.open(r["path"]).convert("RGB")
        return self.tf(im), torch.tensor(r["target"], dtype=torch.float32), torch.tensor(r["weight"], dtype=torch.float32)


def metrics(s, rows):
    t = np.array([r["target"] for r in rows])
    flag, clean = t >= TEACHER_T, t < TEACHER_T
    m = dict(n_flag=int(flag.sum()), n_clean=int(clean.sum()))
    m["recall"] = float((s[flag] >= TEACHER_T).mean()) if flag.any() else float("nan")
    m["fp"] = float((s[clean] >= TEACHER_T).mean()) if clean.any() else float("nan")
    sf = np.sort(s[flag])
    m["t99"] = float(sf[int(math.floor(0.01 * len(sf)))]) if len(sf) else TEACHER_T
    m["fp99"] = float((s[clean] >= m["t99"]).mean()) if clean.any() else float("nan")
    h = np.array([r["hand"] if r["hand"] is not None else -1 for r in rows])
    if (h >= 0).any():
        m["hand_recall"] = float((s[h == 1] >= m["t99"]).mean()) if (h == 1).any() else float("nan")
        m["hand_fp"] = float((s[h == 0] >= m["t99"]).mean()) if (h == 0).any() else float("nan")
    return m


@torch.no_grad()
def evaluate(model, loader, dev):
    model.eval()
    out = []
    for x, _, _ in loader:
        with torch.autocast(dev, dtype=torch.bfloat16, enabled=dev == "cuda"):
            z = model(x.to(dev, non_blocking=True).contiguous(memory_format=torch.channels_last)).float()
        out.append(z.softmax(-1)[:, 1].cpu())
    return torch.cat(out).numpy()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="efficientnet_b2")
    ap.add_argument("--epochs", type=int, default=40)
    ap.add_argument("--bs", type=int, default=32)
    ap.add_argument("--lr", type=float, default=4e-4)
    ap.add_argument("--wd", type=float, default=0.05)
    ap.add_argument("--workers", type=int, default=min(4, os.cpu_count() or 1))
    ap.add_argument("--ema", type=float, default=0.9995)
    ap.add_argument("--pos-frac", type=float, default=0.25)  # 0: plain shuffle
    ap.add_argument("--resume", action="store_true")
    a = ap.parse_args()
    torch.manual_seed(0)
    dev = "cuda" if torch.cuda.is_available() else "cpu"
    out = os.path.join(HERE, "runs", a.model)
    os.makedirs(out, exist_ok=True)

    rows = load_rows()
    tr, va = [r for r in rows if not r["val"]], [r for r in rows if r["val"]]
    nf = sum(r["target"] >= TEACHER_T for r in va)
    print(f"{len(tr)} train, {len(va)} val ({nf} flagged), device {dev}")
    if nf < MIN_FLAGGED:
        print(f"WARNING: only {nf} flagged val pictures: the 99% recall threshold rests on {max(1, nf // 100)} of them")
    for n in EXTRAS:                                         # how each explicit detector alone does on the combined target
        sub = [r for r in va if n in r["extras"]]
        if sub:
            s = np.array([r["extras"][n] for r in sub])
            t = np.array([r["target"] >= TEACHER_T for r in sub])
            print(f"  teacher {n} @0.5: recall {(s[t] >= 0.5).mean():.3f}  fp {(s[~t] >= 0.5).mean():.4f}")

    # Windows spawns each worker with its own torch: too many run out of page file (error 1455)
    kw = dict(pin_memory=dev == "cuda", persistent_workers=a.workers > 0)
    sampler = None
    if a.pos_frac > 0:                                       # flagged pictures as this share of every epoch
        pos = np.array([r["target"] >= TEACHER_T for r in tr])
        sw = np.where(pos, a.pos_frac / max(1, pos.sum()), (1 - a.pos_frac) / max(1, (~pos).sum()))
        sampler = torch.utils.data.WeightedRandomSampler(torch.as_tensor(sw, dtype=torch.double), len(tr), generator=torch.Generator().manual_seed(0))
        print(f"sampling flagged pictures as {a.pos_frac:.0%} of each epoch ({pos.sum()} of {len(tr)})")
    tl = DataLoader(Pics(tr, train_tf()), batch_size=a.bs, shuffle=sampler is None, sampler=sampler, drop_last=True,
                    num_workers=a.workers, **kw)
    vl = DataLoader(Pics(va, val_tf()), batch_size=a.bs * 2, num_workers=min(2, a.workers), **kw)

    model = timm.create_model(a.model, pretrained=True, num_classes=2, drop_rate=0.2, drop_path_rate=0.1)
    model = model.to(dev).to(memory_format=torch.channels_last)
    ema = timm.utils.ModelEmaV3(model, decay=a.ema)
    opt = torch.optim.AdamW(model.parameters(), lr=a.lr, weight_decay=a.wd)
    steps, warm = a.epochs * len(tl), len(tl)
    sched = torch.optim.lr_scheduler.LambdaLR(
        opt, lambda i: (i + 1) / warm if i < warm else 0.5 * (1 + math.cos(math.pi * (i - warm) / max(1, steps - warm))))
    start, best = 0, float("inf")
    if a.resume and os.path.exists(os.path.join(out, "last.pt")):
        ck = torch.load(os.path.join(out, "last.pt"), map_location=dev, weights_only=False)
        model.load_state_dict(ck["model"])
        ema.module.load_state_dict(ck["state"])
        opt.load_state_dict(ck["opt"])
        sched.load_state_dict(ck["sched"])
        start, best = ck["epoch"] + 1, ck["best"]
        print(f"resumed at epoch {start}, best fp@99 {best:.4f}")

    for ep in range(start, a.epochs):
        model.train()
        t0, tot, n = time.time(), 0.0, 0
        for x, y, w in tl:
            x = x.to(dev, non_blocking=True).contiguous(memory_format=torch.channels_last)
            y, w = y.to(dev), w.to(dev)
            with torch.autocast(dev, dtype=torch.bfloat16, enabled=dev == "cuda"):
                z = model(x).float()
            loss = (F.binary_cross_entropy_with_logits(z[:, 1] - z[:, 0], y, reduction="none") * w).sum() / w.sum()
            opt.zero_grad(set_to_none=True)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 2.0)
            opt.step()
            sched.step()
            ema.update(model)
            tot, n = tot + loss.item() * len(x), n + len(x)
        m = metrics(evaluate(ema.module, vl, dev), va)
        hand = f"  hand recall {m['hand_recall']:.3f} fp {m['hand_fp']:.4f}" if "hand_recall" in m else ""
        print(f"ep {ep + 1}/{a.epochs} loss {tot / max(1, n):.4f} | @0.12 recall {m['recall']:.3f} fp {m['fp']:.4f} | "
              f"99% recall at t={m['t99']:.4f}: fp {m['fp99']:.4f}{hand} | {time.time() - t0:.0f}s", flush=True)
        ck = dict(model_name=a.model, state=ema.module.state_dict(), threshold=m["t99"], metrics=m, epoch=ep)
        if m["fp99"] < best:
            best = m["fp99"]
            torch.save(ck, os.path.join(out, "best.pt"))
            print(f"  best so far (threshold {m['t99']:.4f})")
        torch.save(dict(ck, model=model.state_dict(), opt=opt.state_dict(), sched=sched.state_dict(), best=best),
                   os.path.join(out, "last.pt"))


if __name__ == "__main__":
    try:
        main()
    except BaseException:                                    # persistent workers keep a failed run (and its VRAM) alive
        import traceback
        traceback.print_exc()
        os._exit(1)
