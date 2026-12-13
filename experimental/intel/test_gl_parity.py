"""Exercise the readback comparison without a guest or a Metal device."""
from pathlib import Path
import runpy
import unittest

bridge = runpy.run_path(str(Path(__file__).with_name('test-gl-bridge.py')))
compare = bridge['compare_scenes']
size = bridge['FRAME']


class ParityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.local = b''.join(bytes((j % 256, j // 256 % 256, scene, 255))
                             for scene in (20, 40, 60) for j in range(size // 4))

    def test_rounding_and_unused_alpha(self):
        other = bytearray(self.local)
        other[0] += 1
        other[3] = 0
        compare(self.local, other)

    def test_invalid_captures(self):
        for data in (self.local[:-1], self.local + b'x', bytes(3 * size), self.local[:size] * 3):
            with self.assertRaises(ValueError):
                compare(data, data)

    def test_single_pixel_difference(self):
        with self.assertRaisesRegex(ValueError, "RGB delta"):
            compare(self.local, b'\x02' + self.local[1:])
