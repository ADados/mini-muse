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

"""components/muse/muse_prompts.c: how a Bluetooth pairing code is read aloud,
and the prompt pack's layout (prompts/voice_prompts.pcm)."""

import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACK = ROOT / "components/muse/prompts/voice_prompts.pcm"

HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include "muse_prompts.h"
int main(int argc, char **argv) {
    int8_t ids[40];
    int n = muse_prompts_code_sequence((uint32_t)strtoul(argv[1], NULL, 10), ids);
    for (int i = 0; i < n; i++) printf("%d ", ids[i]);
    printf("\n");
    return 0;
}
'''


class MusePrompts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        out = Path(cls.tmp.name)
        (out / "sdkconfig.h").write_text("")
        (out / "h.c").write_text(HARNESS)
        cls.exe = out / "h"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-I", str(out), "-I", str(ROOT / "components/muse"),
                        str(out / "h.c"), str(ROOT / "components/muse/muse_prompts.c"), "-o", str(cls.exe)],
                       check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def sequence(self, code):
        out = subprocess.run([str(self.exe), str(code)], check=True, capture_output=True, text=True).stdout
        return [int(x) for x in out.split()]

    def test_code_read_twice_in_two_groups(self):
        once = [1, 2, 3, -1, 4, 5, 6, -1, -1]
        self.assertEqual(self.sequence(123456), [10, -1] + once + once)

    def test_leading_zeros_are_read(self):
        once = [0, 0, 7, -1, 0, 4, 2, -1, -1]
        self.assertEqual(self.sequence(7042), [10, -1] + once + once)

    def test_fits_the_callers_buffer(self):
        self.assertLessEqual(len(self.sequence(999999)), 40)

    def test_pack_has_every_prompt(self):
        data = PACK.read_bytes()
        self.assertEqual(data[:4], b"MVP1")
        (count,) = struct.unpack_from("<I", data, 4)
        self.assertEqual(count, 13)
        body = 8 + count * 8
        for i in range(count):
            off, samples = struct.unpack_from("<II", data, 8 + i * 8)
            self.assertGreater(samples, 1600, i)            # at least 0.1 s of speech
            self.assertLessEqual(body + (off + samples) * 2, len(data))


if __name__ == "__main__":
    unittest.main()
