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

"""main/update_check_core.h: reading the owner's update file and resolving the
image's address (the device's updates from a website, update_check.h)."""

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
#include "update_check_core.h"
int main(int argc, char **argv) {
    char version[UPDATE_VERSION_MAX], bin[UPDATE_URL_MAX];
    if (argv[1][0] == 'r') {
        bool ok = update_resolve(argv[2], argv[3], bin, sizeof(bin));
        printf("%s %s\n", ok ? "ok" : "no", ok ? bin : "");
        return 0;
    }
    update_decision_t d = update_decide(argv[2], argv[3], argv[4], version, bin);
    printf("%d|%s|%s\n", (int)d, version, bin);
    return 0;
}
'''

BASE = "https://my.site.dev/device/firmware/latest.json"


class UpdateCheckCore(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        out = Path(cls.tmp.name)
        (out / "h.c").write_text(HARNESS)
        cls.exe = out / "h"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-I", str(ROOT / "main"),
                        str(out / "h.c"),
                        *cjson_source(cjson_dir()), "-lm", "-o", str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_h(self, *args):
        return subprocess.run([str(self.exe), *args], check=True, capture_output=True, text=True).stdout.strip()

    def resolve(self, base, href):
        return self.run_h("r", base, href)

    def decide(self, body, running="1.0.0+gaaaa", base=BASE):
        d, version, url = self.run_h("d", body, base, running).split("|")
        return int(d), version, url

    def test_relative_names_sit_beside_the_json(self):
        self.assertEqual(self.resolve(BASE, "muse-gadget.bin"),
                         "ok https://my.site.dev/device/firmware/muse-gadget.bin")
        self.assertEqual(self.resolve(BASE, "/fw/a.bin"), "ok https://my.site.dev/fw/a.bin")
        self.assertEqual(self.resolve("https://my.site.dev", "a.bin"), "ok https://my.site.dev/a.bin")
        self.assertEqual(self.resolve(BASE + "?x=1/2", "a.bin"),
                         "ok https://my.site.dev/device/firmware/a.bin")

    def test_only_https(self):
        self.assertEqual(self.resolve(BASE, "https://cdn.example/a.bin"), "ok https://cdn.example/a.bin")
        for href in ("http://my.site.dev/a.bin", "//evil/a.bin", "ftp://x/a.bin", "", "a b.bin", 'a".bin'):
            with self.subTest(href=href):
                self.assertEqual(self.resolve(BASE, href), "no")
        self.assertEqual(self.resolve("http://my.site.dev/latest.json", "a.bin"), "no")

    def test_a_different_version_is_installed(self):
        self.assertEqual(self.decide('{"version":"1.0.0+gbbbb","url":"muse-gadget.bin"}'),
                         (1, "1.0.0+gbbbb", "https://my.site.dev/device/firmware/muse-gadget.bin"))

    def test_the_same_version_does_nothing(self):
        self.assertEqual(self.decide('{"version":"1.0.0+gaaaa","url":"muse-gadget.bin"}')[0], 0)

    def test_anything_else_is_not_an_update(self):
        for body in ('', 'not json', '{"version":"2"}', '{"url":"a.bin"}', '{"version":"","url":"a.bin"}',
                     '{"version":"2","url":"http://x/a.bin"}', '{"version":2,"url":"a.bin"}',
                     '{"version":"' + "9" * 80 + '","url":"a.bin"}'):
            with self.subTest(body=body):
                self.assertEqual(self.decide(body)[0], 2)


if __name__ == "__main__":
    unittest.main()
