"""Checkpoint -> models/hey_hudhud.pte + hey_hudhud.json for the firmware.

Exports the int8 program (export_pte.py), picks the detector's cutoffs from
the float model's measured false wakes per hour, and checks the quantized
model against the float one on held-out wake words.
"""

import argparse
import copy
import hashlib
import json
from pathlib import Path

import numpy as np
import torch
from mmap_ninja.ragged import RaggedMmap

import export_pte as E
import train as T
from model import (FINAL_FRAMES, FIRST_FILTERS, FIRST_KERNEL, KERNELS, POINTWISE, STATE_CHANNELS,
                   STATE_LENGTHS, STRIDE, WINDOW_FRAMES, MixedNet, StreamingMixedNet, zero_states)

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "data"


def quantized_stream(q, feats_u16):
    """PT2E fake-quant streaming probabilities, aligned like T.step_probs."""
    f = torch.from_numpy(feats_u16.astype(np.float32) * T.SCALE).T.contiguous()
    f = f[:, 2:]   # stride phase as the full model: first step ends at frame W-1 (mod 3)
    out, _ = E.stream_steps(q, f, zero_states())
    return np.array([float(p) for p in out])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ckpt", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True, help="models/ directory")
    ap.add_argument("--fa-targets", default="0.25,0.5,1.5", help="false wakes/hour for low,default,high")
    args = ap.parse_args()
    device = torch.device("mps" if torch.backends.mps.is_available() else "cpu")
    net = MixedNet()
    net.load_state_dict(torch.load(args.ckpt, map_location="cpu"))
    net.eval()

    # Cutoffs: false wakes per hour on all held-out ambient audio (DiPCo + CHiME-6 dev).
    amb = [RaggedMmap(str(DATA / "neg/dinner_party_eval/testing_ambient/dipco_u01_ch1_mmap"))[i] for i in range(10)]
    amb += [RaggedMmap(str(DATA / "neg/dinner_party_eval/validation_ambient/chime6_dev_eval_mmap"))[i] for i in range(4)]
    grid = [round(x, 3) for x in np.arange(0.05, 0.99, 0.01)]
    net.to(device)
    val = T.load_seq("val", "pos")
    recall, fa, hours, _ = T.evaluate(net, device, val, amb, grid)
    vneg = np.concatenate([T.load_seq("val", "neg")[0], T.load_seq("val", "babble")[0]])
    targets = [float(x) for x in args.fa_targets.split(",")]
    chosen = {}
    for name, target in zip(("low", "default", "high"), targets):
        ok = [c for c in grid if fa[c] <= target]
        chosen[name] = min(ok) if ok else max(grid)
    nm = {}
    for name, c in chosen.items():
        nm[name] = float(np.mean([(np.convolve(T.step_probs(net, s, device), np.ones(5) / 5, "valid") > c).any()
                                  for s in vneg]))
    print("cutoffs", chosen, {n: (recall[c], fa[c]) for n, c in chosen.items()}, "near-miss", nm, "hours", hours)

    # Export, calibrating on real features: wake words, near misses, ambient.
    rng = np.random.default_rng(0)
    px, _ = T.load_seq("train", "pos")
    hx = T.load_seq("train", "neg")[0]
    calib = [px[i] * T.SCALE for i in rng.integers(len(px), size=48)]
    calib += [hx[i] * T.SCALE for i in rng.integers(len(hx), size=16)]
    calib += [amb[0][s:s + 600] * T.SCALE for s in rng.integers(0, 100000, size=16)]
    pte = args.out / "hey_hudhud.pte"
    q, et, qp, report, ops = E.export(copy.deepcopy(net).cpu(), calib, pte)
    assert ops == [] and report["cpu_ops"] == [] and report["partitions"] == 1, (ops, report)
    print("io qparams", qp)

    # Quantized vs float on held-out wake words.
    net.to(device)
    diffs, agree = [], 0
    for i in range(0, len(val[0]), 16):
        fp = T.step_probs(net, val[0][i], device)
        qq = quantized_stream(q, val[0][i])[-len(fp):]
        diffs.append(np.abs(fp - qq).max())
        c = chosen["default"]
        agree += int((np.convolve(fp, np.ones(5) / 5, "valid") > c).any() ==
                     (np.convolve(qq, np.ones(5) / 5, "valid") > c).any())
    n_checked = len(range(0, len(val[0]), 16))
    print(f"quantized vs float: max |dp| median {np.median(diffs):.3f} max {np.max(diffs):.3f}; "
          f"same detection on {agree}/{n_checked}")

    states = []
    for k, (c, l) in enumerate(zip(STATE_CHANNELS, STATE_LENGTHS)):
        s, z = qp["inputs"][k + 1]
        so, zo = qp["outputs"][k + 1]
        assert (s, z) == (so, zo), "state qparams differ in and out"
        states.append({"shape": [1, c, l, 1], "dtype": "int8", "scale": s, "zero_point": z})
    data = pte.read_bytes()
    sidecar = {
        "schema_version": 2,
        "model": "Hey Hudhud streaming MixedNet (microWakeWord architecture), int8",
        "wake_phrase": "Hey Hudhud",
        "pronunciation": "hey hood-hood (Arabic هدهد)",
        "pte_sha256": hashlib.sha256(data).hexdigest(),
        "pte_size": len(data),
        "format": "ExecuTorch program, one ESP-NN delegate call (EspNNBackend), no CPU operators; graph inputs and outputs not memory planned",
        "executorch": {"version": "1.6.0.dev20261112", "esp_idf_component": "pytorch/executorch==1.6.0-dev.20261112"},
        "architecture": {
            "first_conv_filters": FIRST_FILTERS, "first_conv_kernel_size": FIRST_KERNEL, "stride": STRIDE,
            "pointwise_filters": POINTWISE, "mixconv_kernel_sizes": KERNELS, "residual_connection": [0, 0, 0, 0],
            "window_frames": WINDOW_FRAMES, "final_frames": FINAL_FRAMES,
            "parameters": sum(p.numel() for p in net.parameters()),
        },
        "frontend": {
            "implementation": "TensorFlow Lite Micro microfrontend (esphome/esp-micro-speech-features 1.2.3; pymicro-features in training)",
            "sample_rate": 16000, "window_ms": 30, "step_ms": 10, "channels": 40,
            "lower_band_limit_hz": 125.0, "upper_band_limit_hz": 7500.0, "feature": "uint16 * 0.0390625",
        },
        "input": {"shape": [1, 40, 3, 1], "dtype": "int8", "scale": qp["inputs"][0][0], "zero_point": qp["inputs"][0][1],
                  "layout": "channel c of feature frame f (oldest first) at index c * 3 + f",
                  "quantization": "clamp(lrintf(feature / scale) + zero_point, -128, 127)"},
        "output": {"shape": [1, 1], "dtype": "int8", "scale": qp["outputs"][0][0], "zero_point": qp["outputs"][0][1],
                   "probability": "(q - zero_point) * scale"},
        "state": states,
        "state_bytes": int(sum(c * l for c, l in zip(STATE_CHANNELS, STATE_LENGTHS))),
        "state_contract": "each state's output has its input's qparams; pass it back as the next inference's input; initial value is its zero point (float 0)",
        "detector": {"window": 5, "rule": "fire when the mean of the last 5 probabilities is above the cutoff; the window must be full",
                     "refractory_s": 2.0, "cutoffs": chosen},
        "evaluation": {
            "positives": f"{len(val[0])} synthetic clips from Piper voices held out of training "
                         "(en_US-ryan-high, en_GB-semaine-medium, ar_JO-kareem-low), with reverb, noise, babble "
                         "and levels from -55 to -18 dBFS; a hit is a detection within -150..+600 ms of the phrase end",
            "negatives_hours": round(hours, 2),
            "negatives": "DiPCo and CHiME-6 dev dinner-party recordings (microWakeWord's held-out ambient sets)",
            "by_sensitivity": {n: {"cutoff": c, "recall_percent": round(100 * recall[c], 1),
                                   "false_wakes_per_hour": round(fa[c], 2),
                                   "near_miss_accepts_percent": round(100 * nm[n], 1)} for n, c in chosen.items()},
            "real_voices": "not measured",
        },
        "training_data": "see HEY_HUDHUD.md",
    }
    (args.out / "hey_hudhud.json").write_text(json.dumps(sidecar, indent=2, ensure_ascii=False) + "\n")
    print(json.dumps(sidecar["evaluation"]["by_sensitivity"], indent=1))


if __name__ == "__main__":
    main()
