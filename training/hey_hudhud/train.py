"""Train the "Hey Hudhud" MixedNet on Apple Silicon (MPS) or CPU.

Windows of WINDOW_FRAMES feature frames are labelled 1 when they end just
after "hey hudhud" and 0 otherwise: Piper near-miss phrases and babble,
the start of the wake phrase itself (so it waits for the whole phrase), and
microWakeWord's public negative feature sets (speech, music, noise, parties).
"""

import argparse
import glob
import json
import time
from pathlib import Path

import numpy as np
import torch
import torch.nn.functional as F
from mmap_ninja.ragged import RaggedMmap

from model import WINDOW_FRAMES, MixedNet

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "data"
SCALE = 0.0390625
W = WINDOW_FRAMES
POS_AFTER = (0, 24)          # positive: window ends 0..240 ms after the phrase
EARLY = (15, 90)             # negative: window ends 150..900 ms before the phrase ends


class NegPool:
    """Random windows from microWakeWord's negative feature sets."""

    def __init__(self, pattern_weights):
        self.sets, self.weights = [], []
        for pattern, w in pattern_weights:
            for d in sorted(glob.glob(str(DATA / "neg" / pattern))):
                r = RaggedMmap(d)
                self.sets.append(r)
                self.weights.append(w * len(r))
        self.weights = np.asarray(self.weights, np.float64) / sum(self.weights)

    def sample(self, n, rng):
        out = np.empty((n, W, 40), np.uint16)
        which = rng.choice(len(self.sets), size=n, p=self.weights)
        for i, s in enumerate(which):
            r = self.sets[s]
            a = r[int(rng.integers(len(r)))]
            if a.shape[0] < W:
                a = np.concatenate([np.zeros((W - a.shape[0], 40), a.dtype), a])
            st = int(rng.integers(0, a.shape[0] - W + 1))
            out[i] = a[st:st + W]
        return out


def load_seq(split, kind):
    x = np.load(DATA / "feat" / f"{split}_{kind}_x.npy", mmap_mode="r")
    e = np.load(DATA / "feat" / f"{split}_{kind}_end.npy")
    return np.asarray(x), e


def windows_ending(x, idx, ends):
    out = np.empty((len(idx), W, 40), np.uint16)
    for j, (i, e) in enumerate(zip(idx, ends)):
        e = int(min(max(e, W - 1), x.shape[1] - 1))
        out[j] = x[i, e - W + 1:e + 1]
    return out


def spec_augment(b, rng):
    # b: [B, W, 40] float32, mild time and frequency masks
    B = b.shape[0]
    for i in np.where(rng.random(B) < 0.5)[0]:
        f = int(rng.integers(1, 6)); f0 = int(rng.integers(0, 40 - f))
        b[i, :, f0:f0 + f] = 0
        t = int(rng.integers(1, 12)); t0 = int(rng.integers(0, W - t))
        b[i, t0:t0 + t, :] = 0
    return b


def make_batch(data, rng, bs, mix):
    n_pos, n_early, n_hard = (int(bs * m) for m in mix)
    n_neg = bs - n_pos - n_early - n_hard
    px, pe = data["pos"]
    i = rng.integers(len(px), size=n_pos)
    pos = windows_ending(px, i, pe[i] + rng.integers(*POS_AFTER, size=n_pos))
    i = rng.integers(len(px), size=n_early)
    early = windows_ending(px, i, pe[i] - rng.integers(*EARLY, size=n_early))
    hx = data["hard"]
    i = rng.integers(len(hx), size=n_hard)
    hard = windows_ending(hx, i, rng.integers(W - 1, hx.shape[1], size=n_hard))
    neg = data["negpool"].sample(n_neg, rng)
    x = np.concatenate([pos, early, hard, neg]).astype(np.float32) * SCALE
    x = spec_augment(x, rng)
    y = np.concatenate([np.ones(n_pos), np.zeros(bs - n_pos)]).astype(np.float32)
    return torch.from_numpy(x), torch.from_numpy(y)


def to_nchw(x):
    return x.permute(0, 2, 1).unsqueeze(-1)      # [B, W, 40] -> [B, 40, W, 1]


@torch.no_grad()
def step_probs(net, feats, device, chunk=20000):
    """Probabilities every 30 ms over a long [T, 40] uint16 sequence, as the
    streaming model produces them (one per stride-3 step)."""
    net.eval()
    outs = []
    T = feats.shape[0]
    # Process in overlapping chunks; each chunk's positions continue the last.
    start = 0
    while start + W <= T:
        end = min(T, start + chunk + W - 1)
        x = torch.from_numpy(feats[start:end].astype(np.float32) * SCALE).to(device)
        p = torch.sigmoid(net.logits(to_nchw(x[None])))[0].cpu().numpy()
        outs.append(p)
        start += 3 * len(p)
    return np.concatenate(outs) if outs else np.zeros(0)


def detect(probs, cutoff, window=5, refractory_steps=int(2.0 / 0.03)):
    fires, i, buf = [], 0, []
    cool = 0
    for k, p in enumerate(probs):
        buf.append(p)
        if len(buf) > window:
            buf.pop(0)
        if cool > 0:
            cool -= 1
            continue
        if len(buf) == window and sum(buf) / window > cutoff:
            fires.append(k)
            cool = refractory_steps
            buf = []
    return fires


def detect_fast(probs, cutoff, window=5, refractory=int(2.0 / 0.03)):
    if len(probs) < window:
        return 0
    m = np.convolve(probs, np.ones(window) / window, "valid")
    idx = np.where(m > cutoff)[0]
    n, last = 0, -10 ** 9
    for k in idx:
        if k >= last + refractory + window:
            n += 1
            last = k
    return n


def evaluate(net, device, val, ambient, cutoffs):
    net.eval()
    vx, ve = val
    # Recall: fires within -150 ms .. +600 ms of the phrase end (held-out voices).
    hits = {c: 0 for c in cutoffs}
    for i in range(len(vx)):
        p = step_probs(net, vx[i], device)
        # step k sees frames up to 3k + W - 1 + phase; the first step ends at frame W-1
        m = np.convolve(p, np.ones(5) / 5, "valid")
        frames = (np.arange(len(m)) + 4) * 3 + W - 1
        ok = (frames >= ve[i] - 15) & (frames <= ve[i] + 60)
        for c in cutoffs:
            hits[c] += int((m[ok] > c).any())
    recall = {c: hits[c] / len(vx) for c in cutoffs}
    # False wakes per hour on long ambient recordings.
    probs, hours = [], 0.0
    for a in ambient:
        probs.append(step_probs(net, a, device))
        hours += a.shape[0] / 100 / 3600
    fa = {c: sum(detect_fast(p, c) for p in probs) / hours for c in cutoffs}
    return recall, fa, hours, probs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--steps", type=int, default=30000)
    ap.add_argument("--bs", type=int, default=512)
    ap.add_argument("--lr", type=float, default=3e-3)
    ap.add_argument("--neg-weight", type=float, default=4.0)
    ap.add_argument("--out", type=Path, default=ROOT / "runs" / "hudhud")
    ap.add_argument("--eval-every", type=int, default=5000)
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--mix", default="0.25,0.10,0.15", help="batch shares: wake, early wake, Piper near-miss")
    ap.add_argument("--wd", type=float, default=1e-4)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    device = torch.device("mps" if torch.backends.mps.is_available() else "cpu")
    torch.manual_seed(args.seed)
    rng = np.random.default_rng(args.seed)

    px, pe = load_seq("train", "pos")
    hx = np.concatenate([load_seq("train", "neg")[0], load_seq("train", "babble")[0]])
    negpool = NegPool([("speech/training/*_mmap", 1.0), ("no_speech/training/*_mmap", 0.7),
                       ("dinner_party/training/*_mmap", 1.0)])
    data = {"pos": (px, pe), "hard": hx, "negpool": negpool}
    val = load_seq("val", "pos")
    vneg = np.concatenate([load_seq("val", "neg")[0], load_seq("val", "babble")[0]])
    ambient = [RaggedMmap(str(DATA / "neg/dinner_party_eval/testing_ambient/dipco_u01_ch1_mmap"))[i]
               for i in range(10)]
    print(f"pos {len(px)} hard {len(hx)} val pos {len(val[0])} ambient frames {sum(a.shape[0] for a in ambient)}",
          flush=True)

    net = MixedNet().to(device)
    opt = torch.optim.AdamW(net.parameters(), lr=args.lr, weight_decay=args.wd)
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=args.lr, total_steps=args.steps, pct_start=0.05)
    mix = tuple(float(v) for v in args.mix.split(","))
    cutoffs = [0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9]
    t0 = time.time()
    log = []
    for step in range(1, args.steps + 1):
        net.train()
        x, y = make_batch(data, rng, args.bs, mix)
        x, y = to_nchw(x).to(device), y.to(device)
        logit = net.logits(x)[:, -1]
        w = torch.where(y > 0.5, 1.0, args.neg_weight * min(1.0, step / (0.3 * args.steps)) + 1.0)
        loss = (F.binary_cross_entropy_with_logits(logit, y, reduction="none") * w).mean()
        opt.zero_grad(set_to_none=True)
        loss.backward()
        opt.step()
        sched.step()
        if step % 500 == 0:
            with torch.no_grad():
                acc_p = (logit[y > 0.5] > 0).float().mean().item()
                acc_n = (logit[y < 0.5] < 0).float().mean().item()
            print(f"step {step} loss {loss.item():.4f} pos-acc {acc_p:.3f} neg-acc {acc_n:.4f} "
                  f"{time.time() - t0:.0f}s", flush=True)
        if step % args.eval_every == 0 or step == args.steps:
            recall, fa, hours, _ = evaluate(net, device, val, ambient, cutoffs)
            # near-miss accept rate on held-out voices' near-miss phrases
            nm = {c: float(np.mean([any(np.convolve(step_probs(net, s, device), np.ones(5) / 5, "valid") > c)
                                    for s in vneg])) for c in cutoffs}
            row = {"step": step, "recall": recall, "fa_per_hour": fa, "near_miss": nm, "hours": hours}
            log.append(row)
            print(json.dumps(row), flush=True)
            torch.save(net.state_dict(), args.out / f"step{step}.pt")
    torch.save(net.state_dict(), args.out / "final.pt")
    (args.out / "log.json").write_text(json.dumps(log, indent=1))


if __name__ == "__main__":
    main()
