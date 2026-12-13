"""Augment the Piper clips (room reverb, noise, babble, level) and turn them
into microfrontend features, the same front end the firmware runs.

For each clip it writes a 3.2 s feature sequence (uint16, 10 ms frames) with
the frame where the phrase ends, so training can pick windows that end just
after the phrase (positive) or before it is finished (negative).
"""

import argparse
import glob
import random
from multiprocessing import Pool
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy.signal import fftconvolve, resample_poly

from pymicro_features import MicroFrontend

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "data"
SR = 16000
CLIP_S = 3.2
END_AT_S = (2.15, 2.6)  # where the phrase ends inside the clip

_rirs = None
_noises = None
_babble = None


def load_assets():
    global _rirs, _noises, _babble
    _rirs = []
    for f in sorted(glob.glob(str(DATA / "rir" / "*.wav"))):
        a, sr = sf.read(f, dtype="float32")
        if a.ndim > 1:
            a = a[:, 0]
        if sr != SR:
            a = resample_poly(a, SR, sr).astype(np.float32)
        _rirs.append(a / (np.abs(a).max() + 1e-9))
    _noises = []
    for f in sorted(glob.glob(str(DATA / "bg" / "ESC-50-master" / "audio" / "*.wav"))):
        a, sr = sf.read(f, dtype="float32")
        if a.ndim > 1:
            a = a.mean(1)
        a = resample_poly(a, SR, sr).astype(np.float32) if sr != SR else a
        if np.sqrt(np.mean(a ** 2)) > 1e-4:
            _noises.append(a)
    _babble = list(np.load(DATA / "tts" / "train_babble.npy", allow_pickle=True))


def rms(a):
    return float(np.sqrt(np.mean(a.astype(np.float64) ** 2)) + 1e-12)


def colored_noise(n, rng):
    white = rng.standard_normal(n).astype(np.float32)
    kind = rng.integers(3)
    if kind == 0:
        return white
    spec = np.fft.rfft(white)
    f = np.arange(len(spec)) + 1.0
    spec = spec / (np.sqrt(f) if kind == 1 else f)
    return np.fft.irfft(spec, n).astype(np.float32)


def background(n, rng):
    out = np.zeros(n, np.float32)
    r = rng.random()
    if r < 0.45 and _noises:
        a = _noises[rng.integers(len(_noises))]
        a = np.tile(a, int(np.ceil(n / len(a))) + 1)
        s = rng.integers(len(a) - n)
        out += a[s:s + n]
    elif r < 0.75 and _babble:
        pos = 0
        while pos < n:
            b = _babble[rng.integers(len(_babble))].astype(np.float32) / 32768
            take = min(len(b), n - pos)
            out[pos:pos + take] += b[:take]
            pos += take + int(rng.integers(0, SR // 4))
    else:
        out += colored_noise(n, rng)
    return out


def augment(clip_i16, rng, place=True):
    speech = clip_i16.astype(np.float32) / 32768
    if rng.random() < 0.5 and _rirs:
        rir = _rirs[rng.integers(len(_rirs))]
        wet = fftconvolve(speech, rir)[: len(speech) + SR // 4]
        speech = wet * (rms(speech) / rms(wet))
    n = int(CLIP_S * SR)
    if place:
        end = int(rng.uniform(*END_AT_S) * SR)
        start = end - len(speech)
        if start < 0:
            speech = speech[-end:]
            start = 0
    else:
        start = int(rng.integers(0, max(1, n - len(speech))))
        speech = speech[: n - start]
        end = start + len(speech)
    out = np.zeros(n, np.float32)
    out[start:start + len(speech)] = speech
    # Speech level: the speaker's quiet mics put normal speech near -44 dBFS.
    level_db = rng.uniform(-55, -18)
    out *= 10 ** (level_db / 20) / rms(speech)
    if rng.random() < 0.9:
        bg = background(n, rng)
        snr = rng.uniform(-2, 25)
        bg *= (10 ** (level_db / 20) / 10 ** (snr / 20)) / rms(bg)
        out += bg
    out += rng.standard_normal(n).astype(np.float32) * 10 ** (rng.uniform(-80, -60) / 20)
    pcm = np.clip(out * 32768, -32768, 32767).astype(np.int16)
    return pcm, end


def features(pcm):
    fe = MicroFrontend()
    raw = pcm.tobytes()
    feats, i = [], 0
    while i + 320 <= len(raw):
        r = fe.process_samples(raw[i:i + 320])
        i += r.samples_read * 2
        if r.features:
            feats.append(r.features)
    # pymicro_features returns uint16 * 0.0390625; store the uint16.
    return np.rint(np.asarray(feats, np.float32) / 0.0390625).astype(np.uint16)


def work(job):
    seed, clip, place = job
    rng = np.random.default_rng(seed)
    pcm, end = augment(clip, rng, place)
    f = features(pcm)
    # Frame k covers samples up to 160*k + 480; the phrase ends in frame:
    end_frame = max(0, (end - 480) // 160)
    return f, end_frame


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--split", default="train")
    ap.add_argument("--kind", default="pos")
    ap.add_argument("--augs", type=int, default=8)
    ap.add_argument("--workers", type=int, default=9)
    args = ap.parse_args()
    clips = np.load(DATA / "tts" / f"{args.split}_{args.kind}.npy", allow_pickle=True)
    place = args.kind == "pos"
    jobs = [(hash((args.split, args.kind, i, k)) & 0xFFFFFFFF, c, place)
            for i, c in enumerate(clips) for k in range(args.augs)]
    random.Random(0).shuffle(jobs)
    with Pool(args.workers, initializer=load_assets) as pool:
        res = pool.map(work, jobs, chunksize=64)
    T = min(r[0].shape[0] for r in res)
    feats = np.stack([r[0][:T] for r in res])
    ends = np.array([r[1] for r in res], np.int32)
    out = DATA / "feat"
    out.mkdir(exist_ok=True)
    np.save(out / f"{args.split}_{args.kind}_x.npy", feats)
    np.save(out / f"{args.split}_{args.kind}_end.npy", ends)
    print(args.split, args.kind, feats.shape, "end frames", ends.min(), ends.max())


if __name__ == "__main__":
    main()
