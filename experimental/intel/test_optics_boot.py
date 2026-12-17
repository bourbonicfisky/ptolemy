"""Reject partial X1600 boots, even when Darwin got to launchd."""
from pathlib import Path
import json
import runpy
import unittest

checks = runpy.run_path(str(Path(__file__).parent / 'optics/check-boot.py'))
check = checks['check']

BOOT = """Diagnostic X1600 at PCI slot 3
EFI: RV530 display properties delivered
EFI: Optics boot framebuffer selected
S18@3/ATI1600Controller
S18@3/ATIRadeonX1000
S18@3/ATY,Wormy@0/ATIFramebuffer
S18@3/ATY,Wormy@1/ATIFramebuffer
S18@3/ATY,Wormy@0/ATY_Wormy/display0/AppleDisplay
pt-x1600 2 W 6110 4 c0008000
Framebuffer base=0xc0008000 stride=4096 size=1024x768 depth=32
pt-x1600 17 R 000c 4 000071c5
pt-x1600 100 W 0008 1 00000000
pt-x1600 101 R 000c 4 00000460
pt-x1600 102 W 0008 1 00000004
pt-x1600 103 R 000c 4 000003a0
pt-x1600 747 W 0714 4 00000008
pt-ring packets=6 writes=3 draws=1 blits=0 refused=0 faults=0 last=00000000 opcode=0 failed=0
Startup processes observed: LCA, ReportCrash, WindowServer
Startup processes observed: LCA, WindowServer, fontd
PASS: Darwin mounted disk0s3 and started launchd.
"""


class OpticsBootTests(unittest.TestCase):
    @staticmethod
    def menu_trial(motion):
        lines = ['INTERACTION notifications', 'INTERACTION menu bar at 27.125s']
        for i in range(1, 33, 2):
            if motion:
                lines.append('INTERACTION sweep 20 intermediate positions, arrived at 22,6')
            lines.extend([f'INTERACTION {i} open {300 if i == 1 else 60}.25 ms',
                          f'INTERACTION {i+1} close 95.75 ms'])
        return '\n'.join(lines + ['INTERACTION PASS 16 open/close pairs'])

    def test_menu_trial(self):
        validate = checks['check_interaction']
        for motion in (False, True):
            log = self.menu_trial(motion)
            bar, times = validate(log, motion)
            self.assertEqual(bar, 27.125)
            self.assertEqual(times, [300.25, 95.75] + [60.25, 95.75] * 15)
            with self.assertRaises(ValueError):
                validate(log, not motion)
            for bad in ('', log + '\n' + log, log.replace('PASS', 'FAIL'),
                        log.replace('3 open', '2 close'), log.replace('60.25', '4000.01'),
                        log.replace('INTERACTION 32 close 95.75 ms', '')):
                with self.assertRaises(ValueError):
                    validate(bad, motion)

    def test_menu_sweep_must_reach_icon(self):
        log = self.menu_trial(True)
        for bad in (log.replace('20 intermediate', '5 intermediate', 1),
                    log.replace('22,6', '22,760', 1)):
            with self.assertRaisesRegex(ValueError, 'cursor sweep'):
                checks['check_interaction'](bad, True)

    def test_platform_startup(self):
        platform = checks['check_platform']
        records = 'DataHub: FSBFrequency\nDataHub: system-id\nDataHub: Model\n'
        with self.assertRaisesRegex(ValueError, 'AppleSMBIOS'):
            platform(records + BOOT)
        records += 'Registering: IOService:/AppleACPIPlatformExpert/bios/AppleSMBIOS\n'
        with self.assertRaisesRegex(ValueError, 'ReportCrash'):
            platform(records + BOOT)
        with self.assertRaisesRegex(ValueError, 'samples'):
            platform(records)
        clean = records + BOOT.replace('ReportCrash, ', '')
        platform(clean)
        for key in ('FSBFrequency', 'system-id', 'Model'):
            with self.assertRaisesRegex(ValueError, key):
                platform(clean.replace('DataHub: ' + key, ''))

    def test_audio_timing(self):
        audio = checks['check_audio']
        trace = 'AppleUSBAudioDevice/AppleUSBAudioEngine\nAudio Output/AppleUSBAudioStream'
        audio(trace)
        for warning in ('clock_get_uptime () value changed radically', '::clipIfNecessary() - Error',
                        'usb-audio: output overrun', 'Could not set samplerate'):
            with self.assertRaisesRegex(ValueError, 'timing'):
                audio(trace + warning)
        with self.assertRaisesRegex(ValueError, 'missing'):
            audio('')

    def test_desktop(self):
        logged_in = BOOT + 'Startup processes observed: Dock, Finder, WindowServer, fontd\n'
        self.assertTrue(check(logged_in, desktop=True))
        for log in (BOOT, logged_in + 'Startup processes observed: Finder, WindowServer, fontd\n'):
            with self.assertRaisesRegex(ValueError, 'Finder and Dock'):
                check(log, desktop=True)

    def test_primary(self):
        self.assertTrue(check(BOOT, True))
        for w, h in [(1280, 800), (1600, 900), (1920, 1080)]:
            wide = BOOT.replace('1024x768', f'{w}x{h}')
            with self.assertRaisesRegex(ValueError, 'framebuffer mismatch'):
                check(wide, True)
            self.assertTrue(check(wide.replace('stride=4096', f'stride={w * 4}'), True))
        other = BOOT.replace('base=0xc0008000', 'base=0xc8000000')
        self.assertTrue(check(other))
        with self.assertRaisesRegex(ValueError, 'framebuffer mismatch'):
            check(other, True)

    def test_native_panel(self):
        validate = checks['check_native_gpu']
        report = dict(state='ready', metrics=dict(draws=2, passes=1, batches=1, gpuNS=100, unsupported=0))
        log = BOOT + "Native panel 1600x900\n" + (
            "PASS Finder, Dock, WindowServer, loginwindow, SystemUIServer and color framebuffer after 1 steps\n"
            "Display 6120=640\nDisplay 6134=640\nDisplay 6138=384\nDisplay 22c=c8\n"
            "Optics probes=1 timeouts=0\n")
        log += ''.join(f"Guest GPU {i} milestone\n" for i in range(1, 7))
        log += "pt-metal " + json.dumps(report) + "\n"
        validate(log)
        end = ("Guest requested ACPI power off\nPASS guest shutdown via PM1a S5\n"
               "AHCI commands=100 failures=0 sectors read=16 written=8\n")
        with self.assertRaises(ValueError):
            validate(log + "optics-frontend: VRAM watch 0x1234+512: unmapped GPU address")
        validate(log + end, shutdown=True)
        for bad in [log, end + log, log + end.replace('failures=0', 'failures=2')]:
            with self.assertRaises(ValueError):
                validate(bad, shutdown=True)
        for key, replacement in (("1600x900", "1920x1080"), ("6138=384", "6138=320"),
                                 ("22c=c8", "22c=c7"), ("Guest GPU 5", "Guest GPU 4"),
                                 ("timeouts=0", "timeouts=1"), ("refused=0", "refused=1"),
                                 ("pt-metal ", "missing ")):
            with self.subTest(key=key), self.assertRaises(ValueError):
                validate(log.replace(key, replacement))

    def test_native_audio_requires_playback(self):
        validate = checks['check_native_audio']
        log = ("PASS Finder, Dock, WindowServer, loginwindow, SystemUIServer and color framebuffer after 10 steps\n"
               "20  requested /usr/bin/afplay\nPASS guest afplay and nonzero USB PCM\n"
               "USB audio config=1 starts=1 packets=10 frames=441 nonzero=321\n")
        self.assertEqual(validate(log), (441, 321))
        for old, new in [('afplay', 'missing'), ('config=1', 'config=0'), ('starts=1', 'starts=0'),
                         ('441', '451'), ('321', '0'), ('321', '442')]:
            with self.assertRaises(ValueError):
                validate(log.replace(old, new))
        for bad in [log + log, log + 'Stop after 1 step\n']:
            with self.assertRaises(ValueError):
                validate(bad)

    def test_metal_requires_timed_draws(self):
        metrics = dict(draws=2, passes=1, batches=1, gpuNS=100, unsupported=0)

        def sample(state='ready', **changes):
            return 'pt-metal ' + json.dumps(dict(state=state, metrics={**metrics, **changes})) + '\n'

        self.assertTrue(check(BOOT + sample(gpuNS=0) + sample(), metal=True))
        for extra in ['', sample(gpuNS=None), sample(draws=0), sample(batches=0), sample(passes=0),
                      sample() + sample('failed'), sample(unsupported=1)]:
            with self.subTest(extra=extra), self.assertRaisesRegex(ValueError, 'Metal'):
                check(BOOT + extra, metal=True)
        with self.assertRaisesRegex(ValueError, 'AppleDisplay'):
            check(BOOT.replace('AppleDisplay', 'missing') + sample(), metal=True)

    def test_malformed_metal_reports(self):
        for data in ('{', 'null', '{"metrics":[]}', '{"metrics":{"gpuNS":"1"}}',
                     '{"metrics":{"passes":true}}', '{"metrics":{"draws":-1}}'):
            with self.subTest(data=data), self.assertRaisesRegex(ValueError, 'Metal'):
                check(BOOT + 'pt-metal ' + data, metal=True)

    def test_primary_requires_draw(self):
        idle = BOOT.replace('draws=1', 'draws=0')
        self.assertTrue(check(idle))
        with self.assertRaisesRegex(ValueError, 'No completed'):
            check(idle, True)

    def test_late_refusal(self):
        with self.assertRaisesRegex(ValueError, 'refused draw'):
            check(BOOT + 'optics-frontend: draw refused (opcode 34): unsupported US instruction', True)

    def test_initial_clocks(self):
        for old, new in [('00000460', '00000000'), ('000003a0', '00000000'),
                         ('R 000c 4 00000460', 'W 000c 4 00000460'),
                         ('0008 1 00000004', '0008 1 00000084')]:
            with self.subTest(old=old), self.assertRaisesRegex(ValueError, 'clocks'):
                check(BOOT.replace(old, new), True)

    def test_primary_startup(self):
        with self.assertRaisesRegex(ValueError, 'AppleDisplay'):
            check(BOOT.replace('AppleDisplay', 'missing'), True)
        with self.assertRaisesRegex(ValueError, 'GUI startup incomplete'):
            check(BOOT + 'Startup processes observed: LCA, ReportCrash, WindowServer', True)

    def test_display_failure(self):
        self.assertFalse(check(BOOT + 'set_display_mode_and_vram failed'))
        self.assertFalse(check(BOOT + 'getPixelInformation() result:E00002C2'))

    def test_missing_evidence(self):
        for marker in ('ATIRadeonX1000', 'ATI1600Controller', 'Wormy@0', 'Wormy@1',
                       '000071c5', '00000008', 'pt-ring'):
            with self.subTest(marker=marker), self.assertRaises(ValueError):
                check(BOOT.replace(marker, 'missing'))

    def test_device_failures(self):
        with self.assertRaises(ValueError):
            check(BOOT + 'panic(cpu 1')
        for marker in ('faults', 'refused', 'failed'):
            with self.subTest(marker=marker), self.assertRaises(ValueError):
                check(BOOT.replace(marker + '=0', marker + '=1'))

    def test_native_halo(self):
        validate = checks['check_native_halo']
        report = dict(state='ready', metrics=dict(draws=2, passes=1, batches=1, gpuNS=100, unsupported=0))
        log = ("Native panel 1600x900\n"
               "PASS Finder, Dock, WindowServer, loginwindow, SystemUIServer and color framebuffer after 1 steps\n"
               "Guest process Halo pid=100\nSelecting Run Time Demo\nConfirmed Run Time Demo, clicking OK\n"
               "Halo observation complete, audio frames=50000 nonzero=44100\n"
               "Display 6120=340\nDisplay 6134=320\nDisplay 6138=258\nDisplay 22c=68\n"
               "Captured 800x600 pitch=832\nOptics probes=1 timeouts=0\n") + BOOT + 'pt-metal ' + json.dumps(report) + '\n'
        pixels = bytes(range(251)) * 7650
        pixels = pixels[:800*600*4]
        validate(log, pixels)
        for old, new in [('22c=68', '22c=c8'), ('44100', '44099'), ('Confirmed', 'Missing'),
                         ('faults=0', 'faults=1'), ('Captured', 'Budget exhausted\nCaptured')]:
            with self.subTest(old=old), self.assertRaises(ValueError):
                validate(log.replace(old, new), pixels)
        for bad in (pixels[:-4], pixels + b'pad', bytes(len(pixels))):
            with self.assertRaises(ValueError):
                validate(log, bad)
