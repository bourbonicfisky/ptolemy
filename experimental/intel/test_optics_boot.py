"""Reject partial X1600 boots, even when Darwin got to launchd."""
from pathlib import Path
import json
import runpy
import unittest

check = runpy.run_path(str(Path(__file__).parent / 'optics/check-boot.py'))['check']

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
    def test_primary(self):
        self.assertTrue(check(BOOT, True))
        other = BOOT.replace('base=0xc0008000', 'base=0xc8000000')
        self.assertTrue(check(other))
        with self.assertRaisesRegex(ValueError, 'framebuffer mismatch'):
            check(other, True)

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
