# SPDX-License-Identifier: GPL-2.0-or-later
import csv
import io
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import geekbench as gb


class GeekbenchTest(unittest.TestCase):
    def setUp(self):
        self.images = [bytes([n])*3990 for n in (1, 2, 3)]
        labels = dict(zip(map(gb.fingerprint, self.images), ('A', 'B', gb.END)))
        mapping = patch.dict(gb.WORKLOADS, labels, clear=True)
        mapping.start()
        self.addCleanup(mapping.stop)

    def log(self, interval=1000):
        yield 'label-click 1000000'
        yield 'label 1500000 1000000 1 0 210 19 ' + 'ff'*3990
        for i, image in enumerate(self.images):
            ns = (101+i*interval)*1000000
            yield f'label {ns} {ns-50000000} {i*400} {i*200} 210 19 {image.hex()}'
        yield 'label-end 50 50000000 10000000'

    def test_workloads(self):
        run = gb.read_run(self.log())
        a, b, total = run.rows()
        self.assertEqual(a, ('A', 0.1, 1, 0.95, 1.05, 400, 200))
        self.assertEqual(b[1], 1.1)
        self.assertEqual(total[2:5], (2.1, 2.05, 2.1))

    def test_invalid(self):
        lines = list(self.log())
        for bad in (lines[:-1], lines[:3]+lines[4:], lines[:4]+lines[3:],
                    lines[:4]+lines[1:], lines[:4]+lines[-1:],
                    lines[:3]+[lines[3][:-4]]+lines[4:], lines+lines):
            with self.assertRaises(ValueError):
                gb.read_run(bad)

    def test_pairs(self):
        def run(ms):
            return gb.read_run(self.log(ms))
        out = io.StringIO()
        gb.compare([(run(1000), run(ms)) for ms in (800, 1020, 1200)], out)
        row = next(csv.DictReader(io.StringIO(out.getvalue())))
        self.assertEqual([row[k] for k in ('faster', 'overlap', 'slower')], ['1']*3)
        self.assertEqual(float(row['median_paired_change_pct']), 2)

    def test_mismatched_cpus(self):
        runs = [gb.read_run([f'Test control offline cpus={n}', *self.log()]) for n in (1, 2)]
        with self.assertRaises(ValueError):
            gb.compare([runs], io.StringIO())

    def test_wrong_vm(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            for text in ('', 'Test control offline cpus=2\nlabel-click 1\n'):
                (directory / 'log').write_text(text)
                with self.assertRaises(ValueError):
                    gb.record(directory, 1)
                self.assertFalse((directory / 'cmd').exists())

    def test_record(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            log = directory / 'log'
            log.write_text('Test control offline cpus=2\n')
            lines = list(self.log())

            def drive(folder, text):
                with (folder / 'log').open('a') as stream:
                    if text.startswith('click '):
                        print(*lines[:-1], sep='\n', file=stream)
                    elif text == 'unwatch':
                        print(lines[-1], file=stream)

            with patch.object(gb, 'check_ready'), patch.object(gb, 'command', drive), \
                    patch('sys.stdout', new_callable=io.StringIO) as stdout, \
                    patch('sys.stderr', new_callable=io.StringIO):
                gb.report(gb.load(gb.record(directory, 2)), stdout)
                rows = list(csv.DictReader(io.StringIO(stdout.getvalue())))
                self.assertEqual([r['workload'] for r in rows], ['A', 'B', 'Total from click'])


if __name__ == '__main__':
    unittest.main()
