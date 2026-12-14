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

"""main/notify_check_core.h: the speaker's poll body, the site's answer, WAV
reading and the resampler (spoken notifications, notify_check.h); and
components/muse/muse_lipo.h's battery percentage."""

import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from host_cjson import cjson_dir, cjson_source  # noqa: E402

HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include "notify_check_core.h"
#include "muse_lipo.h"
static size_t readall(const char *path, uint8_t **out) {
    FILE *f = fopen(path, "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    *out = malloc(n ? n : 1); fread(*out, 1, n, f); fclose(f); return (size_t)n;
}
int main(int argc, char **argv) {
    if (argv[1][0] == 'b') {   /* body: mv pct usb rssi n_acks */
        notify_ack_t acks[2] = { { "n1", "played" }, { "n2", "muted" } };
        notify_status_t st = { "MuseGadget-1", "1.0.0", atoi(argv[2]), atoi(argv[3]), argv[4][0] == '1',
                               atoi(argv[5]), 42, "idle", acks, atoi(argv[6]) };
        char out[1024];
        if (!notify_body(&st, out, sizeof(out))) { puts("FULL"); return 0; }
        puts(out);
    } else if (argv[1][0] == 'p') {   /* parse: body base */
        notify_item_t items[NOTIFY_MAX];
        int next = 0, n = notify_parse(argv[2], argv[3], items, NOTIFY_MAX, &next);
        printf("%d %d\n", n, next);
        for (int i = 0; i < n; i++) printf("%s|%s|%s|%d|%d\n", items[i].id, items[i].text, items[i].audio, items[i].chime, items[i].mode);
    } else if (argv[1][0] == 'w') {   /* wav: file */
        uint8_t *b; size_t len = readall(argv[2], &b), data, dlen; int rate, ch;
        bool ok = notify_wav(b, len, &data, &dlen, &rate, &ch);
        printf("%d %zu %zu %d %d\n", ok, ok ? data : 0, ok ? dlen : 0, ok ? rate : 0, ok ? ch : 0);
    } else if (argv[1][0] == 'r') {   /* resample: in_rate out_rate n piece */
        int n = atoi(argv[4]), piece = atoi(argv[5]);
        int16_t *in = malloc(n * 2), *out = malloc(n * 8);
        for (int i = 0; i < n; i++) in[i] = (int16_t)(i * 10);
        notify_rs_t rs; notify_rs_init(&rs, atoi(argv[2]), atoi(argv[3]));
        size_t k = 0;
        for (int i = 0; i < n; i += piece) k += notify_rs_run(&rs, in + i, n - i < piece ? n - i : piece, out + k, n * 4 - k);
        printf("%zu", k);
        for (size_t i = 0; i < k; i++) printf(" %d", out[i]);
        puts("");
    } else if (argv[1][0] == 'l') {
        printf("%d\n", muse_lipo_pct(atoi(argv[2])));
    }
    return 0;
}
'''

BASE = "https://my.site.dev/api/speaker/poll"


def wav(rate=16000, ch=1, bits=16, fmt=1, samples=(1, 2, 3, 4), extra=b""):
    data = b"".join(struct.pack("<h", s) for s in samples)
    fmt_chunk = struct.pack("<HHIIHH", fmt, ch, rate, rate * ch * bits // 8, ch * bits // 8, bits)
    body = b"WAVE" + b"fmt " + struct.pack("<I", 16) + fmt_chunk + extra + b"data" + struct.pack("<I", len(data)) + data
    return b"RIFF" + struct.pack("<I", len(body)) + body


class NotifyCheckCore(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        out = Path(cls.tmp.name)
        (out / "h.c").write_text(HARNESS)
        cls.exe = out / "h"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-I", str(ROOT / "main"),
                        "-I", str(ROOT / "components" / "muse"), str(out / "h.c"),
                        *cjson_source(cjson_dir()), "-lm", "-o", str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_h(self, *args):
        return subprocess.run([str(self.exe), *map(str, args)], check=True, capture_output=True,
                              text=True).stdout.strip()

    def test_body_with_battery_and_acks(self):
        body = json.loads(self.run_h("b", 3912, 71, 1, -55, 2))
        self.assertEqual(body["device"], "MuseGadget-1")
        self.assertEqual(body["battery"], {"mv": 3912, "percent": 71, "usb": True})
        self.assertEqual(body["wifi_rssi"], -55)
        self.assertEqual(body["state"], "idle")
        self.assertEqual(body["ack"], [{"id": "n1", "result": "played"}, {"id": "n2", "result": "muted"}])

    def test_body_without_battery(self):
        body = json.loads(self.run_h("b", 0, -1, 0, 0, 0))
        self.assertEqual(body["battery"], {"mv": None, "percent": None, "usb": False})
        self.assertIsNone(body["wifi_rssi"])
        self.assertEqual(body["ack"], [])

    def parse(self, obj, base=BASE):
        lines = self.run_h("p", obj if isinstance(obj, str) else json.dumps(obj), base).splitlines()
        n, nxt = map(int, lines[0].split())
        return n, nxt, [l.split("|") for l in lines[1:]]

    def test_parse_items_and_relative_audio(self):
        n, nxt, items = self.parse({"notifications": [
            {"id": "a1", "text": "Package arrived", "audio_url": "/audio/a1.mp3"},
            {"id": "a2", "text": "No sound", "chime": False},
            {"text": "no id, skipped"},
            {"id": "a3", "audio_url": "http://insecure/x.mp3"},
        ], "next_poll_s": 120})
        self.assertEqual((n, nxt), (3, 120))
        self.assertEqual(items[0], ["a1", "Package arrived", "https://my.site.dev/audio/a1.mp3", "1", "0"])
        self.assertEqual(items[1], ["a2", "No sound", "", "0", "0"])
        self.assertEqual(items[2], ["a3", "", "", "1", "0"])

    def test_parse_mode(self):
        _, _, items = self.parse({"notifications": [
            {"id": "c", "mode": "chirp"}, {"id": "s", "mode": "speak"}, {"id": "x", "mode": "loud"},
        ]})
        self.assertEqual([i[4] for i in items], ["1", "2", "0"])

    def test_parse_limits(self):
        n, _, _ = self.parse({"notifications": [{"id": str(i)} for i in range(10)]})
        self.assertEqual(n, 3)
        self.assertEqual(self.parse({"next_poll_s": 1})[:2], (0, 15))
        self.assertEqual(self.parse({"next_poll_s": 99999})[:2], (0, 3600))
        self.assertEqual(self.parse({})[:2], (0, 0))
        self.assertEqual(self.parse("<html>")[0], -1)
        self.assertEqual(self.parse("[]")[0], -1)

    def wav_info(self, b):
        p = Path(self.tmp.name) / "a.wav"
        p.write_bytes(b)
        return self.run_h("w", p).split()

    def test_wav(self):
        self.assertEqual(self.wav_info(wav()), ["1", "44", "8", "16000", "1"])
        self.assertEqual(self.wav_info(wav(rate=24000, ch=2))[3:], ["24000", "2"])
        # a LIST chunk before data is skipped
        b = wav()
        b = b[:36] + b"LIST" + struct.pack("<I", 4) + b"abcd" + b[36:]
        self.assertEqual(self.wav_info(b)[:3], ["1", "56", "8"])
        self.assertEqual(self.wav_info(wav(bits=8))[0], "0")
        self.assertEqual(self.wav_info(wav(fmt=3))[0], "0")
        self.assertEqual(self.wav_info(b"ID3\x04 mp3 bytes")[0], "0")

    def resample(self, a, b, n, piece):
        out = list(map(int, self.run_h("r", a, b, n, piece).split()))
        return out[0], out[1:]

    def test_resample_same_rate_is_a_copy(self):
        k, out = self.resample(16000, 16000, 50, 7)
        self.assertEqual(k, 50)
        self.assertEqual(out, [i * 10 for i in range(50)])

    def test_resample_down_and_up_in_pieces(self):
        k1, whole = self.resample(24000, 16000, 300, 300)
        k2, pieces = self.resample(24000, 16000, 300, 13)
        self.assertEqual(whole, pieces)
        self.assertAlmostEqual(k1, 200, delta=1)
        self.assertEqual(whole[:3], [0, 15, 30])
        k, up = self.resample(8000, 16000, 100, 9)
        self.assertAlmostEqual(k, 200, delta=2)
        self.assertEqual(up[:4], [0, 5, 10, 15])

    def test_lipo_percent(self):
        self.assertEqual(self.run_h("l", 4200), "100")
        self.assertEqual(self.run_h("l", 3790), "50")
        self.assertEqual(self.run_h("l", 3200), "0")
        self.assertEqual(self.run_h("l", 3815), "55")


if __name__ == "__main__":
    unittest.main()
