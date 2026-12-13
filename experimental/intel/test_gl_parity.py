"""Exercise the readback comparison without a guest or a Metal device."""
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import socket
import runpy
import unittest

bridge = runpy.run_path(str(Path(__file__).with_name('test-gl-bridge.py')))
compare = bridge['compare_scenes']
size = bridge['FRAME']


class ReportTest(unittest.TestCase):
    def setUp(self):
        self.output = StringIO()
        capture = redirect_stdout(self.output)
        capture.__enter__()
        self.addCleanup(capture.__exit__, None, None, None)


class ParityTests(ReportTest):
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


class TimingTests(ReportTest):
    report = (b"Mean ms geometry 0.021 exchange 1.123 decode 0.202 draw 21.321\n"
              b"Mean pixels submitted 42000\nPtolemy received 302 host frames\n"
              b"Presented 302 frames using Apple Software Renderer\n")

    def read(self, data, runs=False):
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.listen(1)
            with socket.create_connection(listener.getsockname()) as guest:
                guest.sendall(data)
            return bridge['read_timings'](listener, runs)

    def test_complete_report(self):
        self.assertEqual(self.read(self.report * 4), [302] * 4)
        modes = [line.split(',')[0] for line in self.output.getvalue().splitlines()]
        self.assertEqual(modes, ['mode', 'bounded', 'bands', 'bands', 'bounded'])

    def test_encoding_order(self):
        self.assertEqual(self.read(self.report * 4, runs=True), [302] * 4)
        modes = [line.split(',')[0] for line in self.output.getvalue().splitlines()]
        self.assertEqual(modes, ['mode', 'runs', 'mixed', 'mixed', 'runs'])

    def test_reject_fallback_and_invalid_reports(self):
        for data in (self.report * 3, self.report.replace(b'Presented 302', b'Presented 303') * 4,
                     self.report.replace(b'302', b'0') * 4, b'x' * 16385):
            with self.assertRaises(ValueError):
                self.read(data)
