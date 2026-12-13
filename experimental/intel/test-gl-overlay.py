"""Exercise the actual Swift compositor on synthetic QMP frames, without a screen."""
import os
from pathlib import Path
import subprocess
import sys
import struct
import tempfile

if sys.argv[2:] not in ([], ['--metal']):
    raise SystemExit('usage: test-gl-overlay.py DISPLAY [--metal]')
metal = sys.argv[2:] == ['--metal']
W, H = 520, 390
KEY = bytes((0, 127, 255))
BG = bytes((12, 34, 56))
DESKTOP = BG * (W * H)
SOURCE = b''.join(bytes((x % 256, y % 256, 147, 255)) for y in range(360) for x in range(480))


def frame(x, y):
    desktop = bytearray(DESKTOP)
    expected = bytearray((BG + b'\xff') * (W * H))
    for j in range(max(0, -y), min(360, H-y)):
        for i in range(max(0, -x), min(480, W-x)):
            a, b = (j+y)*W+i+x, j*480+i
            desktop[a*3:a*3+3] = KEY
            expected[a*4:a*4+4] = SOURCE[b*4:b*4+4]
    return desktop, expected


def check(root, desktop, expected=None):
    src, output = root / 'input.ppm', root / 'result.rgba'
    src.write_bytes(f'P6\n{W} {H}\n255\n'.encode() + desktop)
    output.unlink(missing_ok=True)
    result = subprocess.run([sys.argv[1], src], timeout=10,
                            env=dict(os.environ, PT_GL_OVERLAY=str(root), PT_OVERLAY_TEST=str(output),
                                     PT_OVERLAY_METAL_TEST='1' if metal else '0'))
    if metal and result.returncode == 77:
        raise SystemExit(77)
    if expected is None:
        assert result.returncode == 1 and not output.exists()
    else:
        assert result.returncode == 0 and output.read_bytes() == expected


with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    path = root / 'gl.rgba'
    desktop, expected = frame(10, 15)
    check(root, desktop)
    path.write_bytes(struct.pack("<ii", 10, 15) + SOURCE[:-1])
    check(root, desktop)
    path.write_bytes(struct.pack("<ii", 10, 15) + SOURCE)
    check(root, DESKTOP, (BG + b"\xff") * (W*H))
    check(root, desktop, expected)
    # The near-blue foreground, darkest supported shadow and threshold
    # boundaries must agree exactly across CPU and Metal implementations.
    keys = [(1,127,255), (0,126,255), (0,128,255), (0,47,95), (0,48,96), (0,49,96), (0,50,96)]
    for index, rgb in enumerate(keys):
        a = 15*W + 10 + index
        desktop[a*3:a*3+3] = bytes(rgb)
        if index in (2, 4, 5):
            color = bytes((v*rgb[2]+127)//255 for v in SOURCE[index*4:index*4+3])
        else:
            color = bytes(rgb)
        expected[a*4:a*4+3] = color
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
    # Hide all four corners but leave a small part of the interior visible.
    obscured = bytearray(DESKTOP)
    visible = bytearray((BG + b'\xff') * (W*H))
    for row in range(100, 150):
        k = row*W+100
        obscured[k*3:k*3+150] = desktop[k*3:k*3+150]
        visible[k*4:k*4+200] = expected[k*4:k*4+200]
    check(root, obscured, visible)
    for offset in [(-60, 10), (80, 10), (5, -90), (5, 80), (-50, -40), (519,389)]:
        path.write_bytes(struct.pack('<ii', *offset) + SOURCE)
        check(root, *frame(*offset))
    for offset in [(-480, 0), (520, 0), (0, -360), (0, 390), (-2**31, 2**31-1)]:
        path.write_bytes(struct.pack('<ii', *offset) + SOURCE)
        check(root, desktop)
    print('Metal' if metal else 'CPU', 'PASS: desktop placement, clipping, foreground coverage, shadow and missing overlay')
