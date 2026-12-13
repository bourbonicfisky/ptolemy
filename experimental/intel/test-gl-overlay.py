"""Exercise the actual Swift compositor on synthetic QMP frames, without a screen."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

W, H = 520, 390
KEY = bytes((0, 127, 255))
TOP = bytes((255, 0, 255))
BOTTOM = bytes((0, 255, 255))
BG = bytes((12, 34, 56))
DESKTOP = BG * (W * H)
SOURCE = b''.join(bytes((x % 256, y % 256, 147, 255)) for y in range(360) for x in range(480))


def frame(x, y):
    desktop = bytearray(DESKTOP)
    expected = bytearray((BG + b'\xff') * (W * H))
    for j in range(max(0, -y), min(360, H-y)):
        for i in range(max(0, -x), min(480, W-x)):
            a, b = (j+y)*W+i+x, j*480+i
            key = KEY
            if (i < 3 or i >= 477) and (j < 3 or j >= 357):
                key = TOP if j < 3 else BOTTOM
            desktop[a*3:a*3+3] = key
            expected[a*4:a*4+4] = SOURCE[b*4:b*4+4]
    return desktop, expected


def check(root, desktop, expected=None):
    src, output = root / 'input.ppm', root / 'result.rgba'
    src.write_bytes(f'P6\n{W} {H}\n255\n'.encode() + desktop)
    output.unlink(missing_ok=True)
    result = subprocess.run([sys.argv[1], src], timeout=10,
                            env=dict(os.environ, PT_GL_OVERLAY=str(root), PT_OVERLAY_TEST=str(output)))
    if expected is None:
        assert result.returncode == 1 and not output.exists()
    else:
        assert result.returncode == 0 and output.read_bytes() == expected


with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    path = root / 'gl.rgba'
    desktop, expected = frame(10, 15)
    check(root, desktop)
    path.write_bytes(SOURCE[:-1])
    check(root, desktop)
    path.write_bytes(SOURCE)
    check(root, DESKTOP)
    check(root, desktop, expected)
    # Cover lower left corner with an opaque foreground window and shadow.
    for y in range(200, H):
        for x in range(10, 300):
            a = y*W+x
            if y == 200:
                desktop[a*3:a*3+3] = bytes((0, 100, 200))
                for c in range(3):
                    expected[a*4+c] = (expected[a*4+c]*200 + 127)//255
            else:
                desktop[a*3:a*3+3] = BG
                expected[a*4:a*4+4] = BG + b'\xff'
    check(root, desktop, expected)
    for offset in [(-60, 10), (80, 10), (5, -90), (5, 80)]:
        check(root, *frame(*offset))
    check(root, frame(-50, -40)[0])  # Only one corner visible.
    print('PASS: desktop placement, clipping, foreground coverage, shadow and missing overlay')
