# SPDX-License-Identifier: GPL-2.0-or-later
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from game_report import disk_windows, host_load, renderer_profile, timedemo, validation, writeback_profile


class GameReportTests(unittest.TestCase):
    def test_invalid_host_load(self):
        with TemporaryDirectory() as root:
            path = Path(root) / 'host-load.txt'
            for rows in ('', 'frame 42 0 nan', 'frame 42 -1 100', 'frame 310 140 200',
                         'frame 100 145 101\nframe 50 140 149', 'frame 42 100'):
                path.write_text(rows)
                with self.subTest(rows=rows), self.assertRaises(ValueError):
                    host_load(path, 300)

    def test_renderer_profile(self):
        start = 'TEST native image 1280x720\n'
        end = 'TEST native image 1920x1080\n'
        rate = ('optics-rate: 1.01 s: draws 1000, CP 15.0 ms (build 4.0, executor 5.0), '
                'deferred 1, waits 0, batches 2, GPU 3.0 ms; CPU VRAM reads 0\n')
        previous = [start, rate, rate, end]
        partial = [start, rate.replace('1000', '9000')]
        for lines in (previous + partial + [rate], previous + partial + [end], []):
            self.assertIsNone(renderer_profile(lines, '1280x720'))
        report = renderer_profile(previous + partial + [rate, rate, end, rate], '1280x720')
        self.assertEqual(report, dict(intervals=2, seconds=2.02, draws=2000, command_ms=30,
                                      gpu_ms=6, command_us_per_draw=15, gpu_us_per_draw=3))

    def test_disk_windows(self):
        with TemporaryDirectory() as root:
            path = Path(root) / 'disk.tsv'
            rows = [f'{i * 250}\t{i * 1024}\t{i}\t{i * 500000}' + '\t0' * 5 + '\n'
                    for i in range(10)]
            path.write_text(''.join(rows))
            windows = disk_windows(path, [0, 600, 810, 1410, 1550, 2100])
            self.assertEqual(len(windows), 1)
            self.assertEqual(windows[0]['sample_ms'], 1250)
            self.assertEqual(windows[0]['read_ms'], 2.5)
            self.assertEqual(windows[0]['read_bytes'], 5120)
            path.write_text(''.join(rows + rows))
            with self.assertRaises(ValueError):
                disk_windows(path, [1000, 1600])

    def test_writeback_profile(self):
        start = 'TEST native image 1280x720\n'
        end = 'TEST native image 1920x1080\n'
        sample = ('time optics-frontend: write-backs 64 (1280x720): per write-back, last 32: '
                  'readback+commit 0.10 ms, GPU wait 0.90 ms, copy 0.20 ms, convert+export 0.17 ms; batches pending before 1.0\n')
        first = [start, sample, end]
        last = [start, sample.replace('720', '65'), sample,
                sample.replace('720', '721').replace('0.20', '0.00'), end]
        profile = writeback_profile(first + last, '1280x720')
        self.assertEqual(profile['groups_of_32'], 2)
        self.assertEqual(profile['median_ms_per_writeback']['copy_convert_export'], .27)
        self.assertEqual(profile['median_ms_per_writeback']['total'], 1.27)
        padded = [start.replace('1280x720', '800x600'),
                  *(sample.replace('1280x720', size) for size in
                    ('832x600', '832x601', '832x602', '864x600', '64x2')), end]
        self.assertEqual(writeback_profile(padded, '800x600')['groups_of_32'], 2)
        for lines in (first + last[:-1], [start, end], [sample]):
            with self.assertRaises(ValueError):
                writeback_profile(lines, '1280x720')

    def test_halo(self):
        text = ('Date / Time: today\r\nHalo.app Frames=4700\r\nTotal Time=140.82s\r\n'
                'Average frame rate=33.38fps\r\nBelow 30fps= 43% (time) 25% (frames)\r\nResolution= 800 x 600')
        result = timedemo('halo', text)
        self.assertEqual(result['fps'], 33.38)
        self.assertEqual(result['resolution'], '800x600')
        self.assertEqual(result['time_below_fps_pct'], {'30': 43})
        with self.assertRaises(ValueError):
            timedemo('halo', text + '\nDate / Time: later\nFrames=4700')
        with self.assertRaises(ValueError):
            timedemo('halo', text.replace('140.82', '90'))

    def test_halo_stalls(self):
        text = ('Frames=4700\nTotal Time=161.62s\nAverage frame rate=29.08fps\n'
                'Below  5fps= 12% (time)  0% (frames) (20.617s spent in 32 frames)')
        self.assertEqual(timedemo('halo', text)['below_5fps'], dict(seconds=20.617, frames=32))
        with self.assertRaises(ValueError):
            timedemo('halo', text.replace('32 frames', '4701 frames'))

    def test_halo_throttle_uses_latest_profile_setting(self):
        run = 'Date / Time: today\r\nFrames=300 Total Time=10s Average frame rate=30fps\r\n'
        first = run + 'Framerate throttle= 30 FPS\r\n'
        self.assertEqual(timedemo('halo', first)['framerate_throttle'], '30 FPS')
        latest = first + run + 'Framerate throttle= No Vsync\r\nSpecular= Yes\r\n'
        self.assertEqual(timedemo('halo', latest)['framerate_throttle'], 'No Vsync')
        self.assertNotIn('framerate_throttle', timedemo('halo', first + run))

    def test_console(self):
        self.assertEqual(timedemo('doom3', '2148 frames rendered in 6.7 seconds = 320.6 fps')['fps'], 320.6)
        self.assertEqual(timedemo('quake3', '100 frames, 5.0 seconds: 20.0 fps\n'
                                  '100 frames, 4.0 seconds: 25.0 fps')['fps'], 25.0)

    def test_window(self):
        with TemporaryDirectory() as root:
            path = Path(root)
            footer = 'blits 400 refused 0 (last GMC 00000000); packets refused 0 (last opcode 36)\n'
            (path / 'start.log').write_text('100 executed\n10 unsupported\n' + footer)
            (path / 'end.log').write_text('160 executed\n40 unsupported\n10 routing\n' + footer)
            scan = path / 'scanout.tsv'
            text = 'start\t0\nframe\t0\nframe\t16\nframe\t32\nframe\t220\n'
            scan.write_text(text)
            with self.assertRaises(ValueError):
                validation(path)
            scan.write_text(text + 'end\t300\n')
            result = validation(path)
            self.assertEqual(result['rejected_draw_pct'], 40)
            self.assertEqual(result['reasons'], {'unsupported': 30, 'routing': 10})
            self.assertEqual(result['changed_raster_gaps_ms']['p95'], 188)
            self.assertEqual(result['changed_raster_gaps_ms']['p50'], 16)
            self.assertNotIn('host_cpu', result)
            load = path / 'host-load.txt'
            load.write_text('frame\t16 160 120.5\nframe\t16 140 384\n')
            self.assertEqual(validation(path)['host_cpu'], dict(
                samples=2, emulator_median_pct=150, other_median_pct=252.25, other_max_pct=384))
            load.unlink()
            for broken in ['16 executed\n' + footer, '160 executed\n40 unsupported\n']:
                (path / 'end.log').write_text(broken)
                with self.assertRaises(ValueError):
                    validation(path)
