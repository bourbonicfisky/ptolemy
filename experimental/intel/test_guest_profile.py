# SPDX-License-Identifier: GPL-2.0-or-later
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest import TestCase

from guest_profile import HEADER, PROFILE, TIMING, guest_report, guest_windows


class GuestProfileTest(TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / 'cpu.tsv'

    def read(self, rows, header=HEADER):
        self.path.write_text(header + '\n' + '\n'.join(rows))
        return guest_windows(self.path, [0, 7900, 8000, 8500, 8516])

    def test_rep_timing(self):
        rows = [f'{t*1000} 0 4 {t*500} 0 3 a ff10 0 0 0 {t*4} '
                f'{t*2} {t} {t*3} {t} 0 {t} {t*2} {t*3} {t}'
                for t in range(7500, 8501, 100)]
        pair, = self.read(rows, PROFILE)
        gap = pair['gap']
        self.assertEqual(gap['copy_bytes'], 1000)
        self.assertEqual(gap['rep_bytes'], 2000)
        self.assertEqual(gap['copy_us'], 500)
        self.assertEqual(gap['fill_us'], 1500)
        self.assertEqual(gap['empty_us'], 1000)
        self.assertEqual(gap['pair_bytes'], 500)
        with self.assertRaisesRegex(ValueError, 'Invalid REP'):
            self.read(rows[:-1] + [rows[-1] + '000'], PROFILE)
        with self.assertRaisesRegex(ValueError, 'Incomplete'):
            self.read(rows, HEADER)

    def test_separate_state_and_time(self):
        rows = []
        for t in range(7500, 8501, 100):
            for cpu in (0, 1):
                halted = int(cpu == 1 and t > 8000)
                rows.append(f'{t*1000} {cpu} 4 {t*500} {halted} 3 {cpu+8:x} ff10 {t} {t} {t} {t}')
        pair, = self.read(rows)
        before, gap = pair['before'], pair['gap']
        self.assertEqual(before['total_cpu_ms'], 500)
        self.assertEqual(before['misses'], 1000)
        self.assertEqual(len(before['top_pcs']), 2)
        self.assertEqual(gap['mode_samples'], {'user': 5, 'halted': 5})
        self.assertEqual(gap['top_pages'], [dict(space=1, pc='0xf000', samples=5)])
        self.assertEqual(gap['min_coverage_pct'], 100)
        self.assertEqual(gap['blocks'], 1000)
        self.assertEqual(gap['start_ms'], 8000)

    def test_clock_and_division(self):
        rows = [f'{t*1000} 0 4 {t*500} 0 3 a ff10 ' + '0 ' * 13 +
                f'{3*t} {2*t} {t}' for t in range(7500, 8501, 100)]
        pair, = self.read(rows, TIMING)
        self.assertEqual(pair['gap']['user_rdtsc'], 1500)
        self.assertEqual(pair['gap']['user_divl'], 1000)
        self.assertEqual(pair['gap']['user_wide_divl'], 500)
        with self.assertRaisesRegex(ValueError, 'Invalid DIV'):
            self.read(rows[:-1] + [rows[-1] + '0'], TIMING)

    def test_clock_bursts_overlap(self):
        rows = []
        for t in range(7500, 8501, 100):
            for cpu in range(3):
                # Two CPUs overlap for 100 ms. CPU 2 copies throughout
                # the first 300 ms, but misses the DIV signature.
                burst = min(max(t - (8000 + cpu * 100), 0), 200) * 1000
                copied = min(max(t - 8000, 0), 300) if cpu == 2 else 0
                wide = burst if cpu < 2 else 0
                rows.append(f'{t*1000} {cpu} 0 {t*1000} 0 3 a ff10 0 0 0 {copied} {copied} '
                            + '0 ' * 8 + f'{burst} {burst*2} {wide}')
        pair, = self.read(rows, TIMING)
        self.assertEqual(pair['before']['clock_bursts']['reads'], 0)
        self.assertEqual(pair['gap']['clock_bursts'], dict(
            episodes=1, first_offset_ms=0, longest_ms=300,
            intervals=4, reads=400000, reads_by_cpu={0: 200000, 1: 200000},
            coverage_ms=300, copy_coverage_ms=300, overlap_ms=300))

    def test_clock_episode_straddles_gap(self):
        rows = []
        for ms in (7500, 7900, 7990, 8010, 8300, 8500):
            reads = min(max(ms - 7990, 0), 310) * 1000
            rows.append(f'{ms*1000} 0 0 {ms*1000} 0 3 a 100 ' + '0 ' * 13
                        + f'{reads} {2*reads} {reads}')
        pair, = self.read(rows, TIMING)
        self.assertEqual(pair['clock_episodes'], [
            dict(offset_ms=-10, duration_ms=310, inside_ms=300)])
        self.assertEqual(pair['gap']['clock_bursts']['reads'], 290000)
        self.assertEqual(pair['before']['user_rdtsc'], 0)

    def test_continuous_window(self):
        frames = [*range(0, 13001, 100), *range(13101, 18302, 100)]
        rows = [f'{t*1000} 0 0 {t*900} 0 3 a ff10 {t} 0 0 0'
                for t in range(8001, 18302, 100)]
        self.path.write_text(HEADER + '\n' + '\n'.join(rows))
        report = guest_report(self.path, frames)
        self.assertEqual(report['guest_windows'], [])
        section = report['guest_continuous']
        self.assertEqual((section['start_ms'], section['duration_ms']), (13101, 5200))
        self.assertEqual(section['misses'], 5200)
        self.assertNotIn('guest_continuous', guest_report(self.path, frames[-30:]))
        self.path.write_text(HEADER + '\n' + '\n'.join(rows[:-10]))
        self.assertNotIn('guest_continuous', guest_report(self.path, frames))

    def test_busy_endpoints(self):
        rows = []
        for t in range(7500, 8501, 100):
            for cpu, rate in enumerate((800, 799, 900, 1000)):
                rows.append(f'{t*1000} {cpu} 0 {t*rate} {int(cpu == 2)} 3 '
                            f'{cpu+1:x} abcd 0 0 0 0')
        pair, = self.read(rows)
        for window in pair.values():
            self.assertEqual(window['samples'], 20)
            self.assertEqual(window['busy_samples'], 10)
            self.assertEqual(window['busy_pages'], [
                dict(space=i, pc='0xa000', samples=5) for i in (1, 4)])
            self.assertEqual(window['busy_pcs'][0]['pc'], '0xabcd')

    def test_invalid_trace(self):
        row = '7500000 0 2 18 0 3 1 1234 4 3 2 1'
        for rows in ([], ['truncated'], [row], [row, row],
                     [row, '7505000 0 0 20 0 3 1 1235 4 1 2 1']):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                self.read(rows)
