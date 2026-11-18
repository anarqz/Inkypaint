# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
from benchmark_scene import check_hub_scene


class HubScene(unittest.TestCase):
    def capture(self, world=True, hud=True, truncate=False):
        width, height = 320, 180
        pixels = bytearray(bytes((40, 100, 180) if world else (0, 0, 0)) * width * height)
        if hud:
            for y in range(int(height * .915), int(height * .945)):
                for x in range(int(width * .08), int(width * .28)):
                    at = 3 * (y * width + x)
                    pixels[at:at + 3] = bytes((20, 220, 180))
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / 'frame.ppm'
            path.write_bytes(b'P6\n320 180\n255\n' + (pixels[:-1] if truncate else pixels))
            return check_hub_scene(path)

    def test_visible_world_and_hud(self):
        self.assertEqual(self.capture()['world_nonblack_ratio'], 1)

    def test_hud_alone_cannot_qualify(self):
        with self.assertRaisesRegex(ValueError, 'world missing despite visible HUD'):
            self.capture(world=False)

    def test_wrong_scene(self):
        with self.assertRaisesRegex(ValueError, 'HUD missing'):
            self.capture(hud=False)

    def test_truncated_capture(self):
        with self.assertRaisesRegex(ValueError, 'truncated'):
            self.capture(truncate=True)


if __name__ == '__main__':
    unittest.main()
