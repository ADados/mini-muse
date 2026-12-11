#!/usr/bin/env python3
# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
"""Makes components/muse/prompts/voice_prompts.pcm, the short spoken prompts a
screenless board plays without a network (muse_prompts.h): the digits 0-9
(a Bluetooth pairing code read aloud) and a few messages. macOS only: it
speaks them with `say` and converts with `afconvert`.

The file: b"MVP1", u32 count, count x (u32 offset, u32 samples), then 16 kHz
mono 16-bit little-endian samples, each prompt trimmed of silence.
Usage: make_voice_prompts.py [VOICE]
"""
import array
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

PROMPTS = ["zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine",
           "Your Bluetooth code is", "Bluetooth setup is on", "Bluetooth setup is off"]
OUT = Path(__file__).resolve().parents[2] / "components/muse/prompts/voice_prompts.pcm"


def trim(samples, floor=300, pad=480):
    loud = [i for i, s in enumerate(samples) if abs(s) > floor]
    if not loud:
        return samples[:0]
    return samples[max(0, loud[0] - pad):loud[-1] + pad]


def main():
    voice = sys.argv[1] if len(sys.argv) > 1 else "Samantha"
    clips = []
    with tempfile.TemporaryDirectory() as tmp:
        for i, text in enumerate(PROMPTS):
            aiff, wav = Path(tmp, f"{i}.aiff"), Path(tmp, f"{i}.wav")
            subprocess.run(["say", "-v", voice, "-r", "170", "-o", str(aiff), text], check=True)
            subprocess.run(["afconvert", "-f", "WAVE", "-d", "LEI16@16000", "-c", "1", str(aiff), str(wav)], check=True)
            with wave.open(str(wav)) as w:
                assert (w.getframerate(), w.getnchannels(), w.getsampwidth()) == (16000, 1, 2)
                samples = array.array("h", w.readframes(w.getnframes()))
            clips.append(trim(samples))
    head = b"MVP1" + struct.pack("<I", len(clips))
    offset, table, body = 0, b"", b""
    for c in clips:
        table += struct.pack("<II", offset, len(c))
        offset += len(c)
        body += c.tobytes()
    OUT.write_bytes(head + table + body)
    print(f"{OUT}: {len(clips)} prompts, {offset / 16000:.1f} s, {OUT.stat().st_size} bytes")


if __name__ == "__main__":
    main()
