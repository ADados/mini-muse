"""The firmware's runner (ww_runner_espnn.cpp + ExecuTorch + ESP-NN C kernels,
built for this host by esp32/tests) against the PyTorch int8 reference, on
the same audio: both get microfrontend features of the same PCM.

Usage: parity.py --ckpt run.pt --repo <mini-muse>/esp32 --deps <wwdeps> wav...
(the repo's models/hey_hudhud.pte must be the export of --ckpt).
"""

import argparse
import copy
import os
import sys
import tempfile
from pathlib import Path

import numpy as np
import soundfile as sf
import torch

import export_pte as E
import finalize as Fz
import train as T
from make_features import features
from model import MixedNet


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ckpt", type=Path, required=True)
    ap.add_argument("--repo", type=Path, required=True)
    ap.add_argument("--deps", type=Path, required=True)
    ap.add_argument("wavs", nargs="+")
    args = ap.parse_args()
    os.environ["MUSE_WAKEWORD_DEPS"] = str(args.deps)
    sys.path.insert(0, str(args.repo / "tests"))
    sys.path.insert(0, str(args.repo))
    import test_muse_wakeword as tm

    class Runner(tm.WakeWordRunner):
        MODEL = "hey_hudhud"
        DEFINES = ["-DCONFIG_MUSE_WAKEWORD_MODEL_HEY_HUDHUD=1"]
    Runner.setUpClass()

    net = MixedNet()
    net.load_state_dict(torch.load(args.ckpt, map_location="cpu"))
    net.eval()
    # Same calibration as finalize.py, so the export is the same program.
    rng = np.random.default_rng(0)
    px, _ = T.load_seq("train", "pos")
    hx = T.load_seq("train", "neg")[0]
    from mmap_ninja.ragged import RaggedMmap
    amb0 = RaggedMmap(str(T.DATA / "neg/dinner_party_eval/testing_ambient/dipco_u01_ch1_mmap"))[0]
    calib = [px[i] * T.SCALE for i in rng.integers(len(px), size=48)]
    calib += [hx[i] * T.SCALE for i in rng.integers(len(hx), size=16)]
    calib += [amb0[s:s + 600] * T.SCALE for s in rng.integers(0, 100000, size=16)]
    with tempfile.TemporaryDirectory() as td:
        pte = Path(td) / "x.pte"
        q, *_ = E.export(copy.deepcopy(net), calib, pte)
        same = pte.read_bytes() == (args.repo / "components/muse_wakeword/models/hey_hudhud.pte").read_bytes()
    print("re-export identical to the repo's model:", same)

    worst = 0
    for wav in args.wavs:
        pcm, sr = sf.read(wav, dtype="int16")
        assert sr == 16000
        raw = Path(tempfile.mkstemp(suffix=".raw")[1])
        raw.write_bytes(pcm.tobytes())
        out = Runner().run_mode("digest", raw, 320)
        c_bytes = np.frombuffer(bytes.fromhex(out[0]), dtype=np.int8)
        c_prob = (c_bytes.astype(np.int32) + 128) / 256.0
        f = features(pcm)
        # The runner's first inference uses frames 0..2 (ring buffer zero before).
        ff = torch.from_numpy(f.astype(np.float32) * T.SCALE).T.contiguous()
        ref, _ = E.stream_steps(q, ff, E.zero_states())
        ref = np.array([float(p) for p in ref])
        n = min(len(ref), len(c_prob))
        d = np.abs(ref[:n] - c_prob[:n])
        worst = max(worst, d.max())
        print(f"{Path(wav).name}: {n} inferences, C max {c_prob.max():.3f}, ref max {ref.max():.3f}, "
              f"|diff| max {d.max():.4f} mean {d.mean():.5f}, exact {np.mean(d < 1e-6):.3f}, {out[1]}")
    Runner.tmp.cleanup()
    print("worst", worst)


if __name__ == "__main__":
    main()
