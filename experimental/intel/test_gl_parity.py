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


class BenchmarkTests(ReportTest):
    local = "Benchmark 240 frames in 6.000000 seconds\nPresented 240 frames using Apple Software Renderer\n"
    remote = local + "Ptolemy received 240 host frames\n"

    def test_fixed_work(self):
        log = self.local + self.remote * 2 + self.local
        self.assertEqual(bridge['benchmark_report'](log), [240, 240])
        rows = self.output.getvalue().splitlines()[1:]
        self.assertEqual([row.split(',')[0] for row in rows], ['local', 'bridge', 'bridge', 'local'])
        self.assertTrue(all(row.endswith(',40.000') for row in rows))

    def test_host_display_requires_acknowledgments_and_no_guest_draws(self):
        run = "Host display acknowledged first frame\n" + self.remote + "Mean pixels submitted 0\n"
        log = self.local + run * 2 + self.local
        self.assertEqual(bridge['benchmark_report'](log, display=True), [240, 240])
        self.assertEqual(self.output.getvalue().count("host,240,"), 2)
        for bad in (log.replace("submitted 0", "submitted 400"),
                    log.replace("Host display acknowledged first frame", "", 1)):
            with self.assertRaises(ValueError):
                bridge['benchmark_report'](bad, display=True)

    def test_incomplete_or_fallback(self):
        valid = self.local + self.remote * 2 + self.local
        for bad in (self.local * 4, self.remote * 4, valid + self.local,
                    valid.replace('received 240', 'received 239'),
                    valid.replace('6.000000', '0.000000'), valid + 'Host disconnected'):
            with self.assertRaises(ValueError):
                bridge['benchmark_report'](bad)
