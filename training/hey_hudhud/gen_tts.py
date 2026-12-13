"""Generate "Hey Hudhud" positives, near-miss negatives and babble with local Piper voices.

Everything runs offline once the voices are downloaded (no keys, no cloud).
Output: one .npz per split with int16 16 kHz clips (object array) and labels.
"""

import argparse
import random
import sys
from math import gcd
from pathlib import Path

import numpy as np
from scipy.signal import resample_poly

from piper import PiperVoice, SynthesisConfig

ROOT = Path(__file__).resolve().parent.parent
VOICES = ROOT / "data" / "voices"

# "Hudhud" is said "hood-hood" (Arabic هدهد). Raw phonemes keep English voices
# from reading it as "hud-hud".
POS_EN = [
    "[[ heɪ hˈʊdhʊd ]]", "[[ hˈeɪ hˈʊdhʊd ]]", "[[ heɪ hˈʊd hʊd ]]", "[[ heɪ hˈudhud ]]",
    "[[ heɪ hˈuːdhuːd ]]", "[[ hˈeɪ, hˈʊdhˈʊd ]]", "[[ heɪ hʊdhˈʊd ]]", "[[ hɛ hˈʊdhʊd ]]",
    "Hey hood-hood", "Hey, hood hood.", "Hey hood hood!", "hey hoodhood",
]
POS_AR = ["هَايْ هُدْهُد", "هَيْ هُدْهُد", "هَايْ، هُدْهُد", "[[ heɪ hˈudhud ]]", "[[ haːj hˈudhud ]]"]

NEG_EN = [
    "hey hood", "hey good", "hey good good", "hey who would", "hey hot dog", "hey buddy",
    "hey dude", "hey google", "hey muse", "hey hold on", "who would", "hey Hudson",
    "hey food food", "hey would you", "hey how did", "hey hug hug", "hey hush hush", "hey dad",
    "hey hello", "hey could you", "good food", "hey cool cool", "hey hum hum", "hoodie",
    "hey robot", "hey hoodie", "head hood", "hey who's good", "hey Judd", "hey, hurry",
    "hey hood rat", "a hood", "hey Huda", "hey hot hot", "hey hood dog", "hey, could I",
    "[[ heɪ hˈʊd ]]", "[[ heɪ hˈʊdhaʊs ]]", "[[ heɪ ɡˈʊdɡʊd ]]", "[[ heɪ hˈʌdsən ]]",
    "[[ heɪ hˈoʊdhoʊd ]]", "[[ heɪ wˈʊdwʊd ]]", "[[ heɪ bˈʊdbʊd ]]", "[[ hˈʊdhʊd ]]",
]
NEG_AR = ["هَايْ هُدَى", "هَادِي", "هَدَف", "هُدُوء", "هَايْ هُود", "هَايْ هِنْد"]

BABBLE_EN = [
    "The weather is lovely today, isn't it?", "Could you pass me the salt please?",
    "I think we should leave a little earlier tomorrow.", "What time does the meeting start?",
    "She said the package would arrive on Thursday.", "Turn left at the next traffic light.",
    "We are going to the market after lunch.", "Did you remember to feed the cat?",
    "That movie was much longer than I expected.", "Let me know when you are ready to go.",
    "The children are playing in the garden.", "I'll call you back in five minutes.",
    "How much does this one cost?", "My phone battery is almost dead.",
    "Hold on, I'm looking for my keys.", "Good morning, how did you sleep?",
]
BABBLE_AR = ["صَبَاحُ الْخَيْر، كَيْفَ حَالُك؟", "أَيْنَ الْمِفْتَاح؟", "سَنَذْهَبُ إِلَى السُّوقِ غَدًا.",
             "الْجَوُّ جَمِيلٌ الْيَوْم.", "هَلْ أَكَلْتَ الْغَدَاء؟"]

# Voices held out of training, used only to measure recall.
VAL_VOICES = {"en_US-ryan-high", "ar_JO-kareem-low", "en_GB-semaine-medium"}


def to16k(audio: np.ndarray, sr: int) -> np.ndarray:
    g = gcd(16000, sr)
    out = resample_poly(audio.astype(np.float32), 16000 // g, sr // g)
    return np.clip(out * 32767, -32768, 32767).astype(np.int16)


def synth(voice, text, sid, rng):
    cfg = SynthesisConfig(
        speaker_id=sid,
        length_scale=rng.uniform(0.75, 1.35),
        noise_scale=rng.uniform(0.4, 0.9),
        noise_w_scale=rng.uniform(0.5, 1.0),
    )
    chunks = list(voice.synthesize(text, syn_config=cfg))
    if not chunks:
        return None
    a = np.concatenate([c.audio_float_array for c in chunks])
    # Trim leading/trailing near-silence so the phrase end is known.
    thr = 0.02 * np.abs(a).max()
    idx = np.where(np.abs(a) > thr)[0]
    if len(idx) == 0:
        return None
    a = a[max(0, idx[0] - 200): idx[-1] + 400]
    return to16k(a, voice.config.sample_rate)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, default=ROOT / "data" / "tts")
    ap.add_argument("--pos-per-speaker", type=int, default=2)
    ap.add_argument("--neg-per-speaker", type=int, default=2)
    ap.add_argument("--babble-per-speaker", type=int, default=1)
    ap.add_argument("--single-speaker-reps", type=int, default=60)
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    rng = random.Random(args.seed)

    sets = {s: {"pos": [], "neg": [], "babble": []} for s in ("train", "val")}
    for onnx in sorted(VOICES.glob("*.onnx")):
        name = onnx.stem
        split = "val" if name in VAL_VOICES else "train"
        voice = PiperVoice.load(str(onnx))
        arabic = name.startswith(("ar_", "fa_"))
        pos = POS_AR if arabic else POS_EN
        neg = NEG_AR + NEG_EN[::3] if arabic else NEG_EN
        babble = BABBLE_AR if arabic else BABBLE_EN
        n_spk = voice.config.num_speakers or 1
        speakers = list(range(n_spk)) if n_spk > 1 else [None]
        reps = 1 if n_spk > 1 else args.single_speaker_reps
        if n_spk > 1 and n_spk < 40:
            reps = max(1, args.single_speaker_reps // n_spk * 2)
        if split == "val":
            reps = max(1, reps // 3)
        count = [0, 0, 0]
        for sid in speakers:
            for _ in range(reps):
                for _ in range(args.pos_per_speaker):
                    a = synth(voice, rng.choice(pos), sid, rng)
                    if a is not None:
                        sets[split]["pos"].append(a); count[0] += 1
                for _ in range(args.neg_per_speaker):
                    a = synth(voice, rng.choice(neg), sid, rng)
                    if a is not None:
                        sets[split]["neg"].append(a); count[1] += 1
                for _ in range(args.babble_per_speaker):
                    a = synth(voice, rng.choice(babble), sid, rng)
                    if a is not None:
                        sets[split]["babble"].append(a); count[2] += 1
        print(f"{name} ({split}, {n_spk} spk): pos {count[0]} neg {count[1]} babble {count[2]}", flush=True)

    for split, d in sets.items():
        for kind, clips in d.items():
            arr = np.empty(len(clips), dtype=object)
            arr[:] = clips
            np.save(args.out / f"{split}_{kind}.npy", arr, allow_pickle=True)
            print(split, kind, len(clips))


if __name__ == "__main__":
    sys.exit(main())
