"""Check the ATI driver path in a completed boot-snow.sh trace, independently of GPU rendering."""
import argparse
from pathlib import Path
import re


def check(log, primary=False):
    if 'panic(cpu' in log or 'Boot failure' in log:
        raise ValueError('Guest boot failed')
    required = [
        'Diagnostic X1600 at PCI slot 3',
        'EFI: RV530 display properties delivered',
        'S18@3/ATI1600Controller',
        'S18@3/ATIRadeonX1000',
        'S18@3/ATY,Wormy@0/',
        'S18@3/ATY,Wormy@1/',
        'PASS: Darwin mounted',
    ]
    for marker in required:
        if marker not in log:
            raise ValueError(f'Missing {marker}')
    for head in (0, 1):
        if not re.search(fr'S18@3/ATY,Wormy@{head}/(?:ATIFramebuffer|ATY_Wormy)(?:/|$)', log, re.M):
            raise ValueError(f'No ATI framebuffer for connector {head}')
    if primary:
        if 'EFI: Optics boot framebuffer selected' not in log:
            raise ValueError('Optics boot display not selected')
        if 'S18@3/ATY,Wormy@0/ATY_Wormy/display0/AppleDisplay' not in log:
            raise ValueError('No AppleDisplay attached to primary ATI framebuffer')
        # ReportCrash also runs on working installer boots. Require the GUI
        # to reach fontd and retain WindowServer in the final sample.
        samples = re.findall(r'^Startup processes observed: (.+)$', log, re.M)
        if not samples or not {'WindowServer', 'fontd'} <= set(samples[-1].split(', ')):
            raise ValueError('Guest GUI startup incomplete, inspect WindowServer')
        primary_address = re.search(r'^pt-x1600 \d+ W 6110 4 ([a-f0-9]{8})$', log, re.M)
        darwin = re.search(r'^Framebuffer base=(0x[0-9a-f]+) stride=4096 size=1024x768 depth=32$', log, re.M)
        if not primary_address or not darwin or int(primary_address[1], 16) != int(darwin[1], 16):
            raise ValueError('EFI and Darwin framebuffer mismatch')
    if not re.search(r'^pt-x1600 \d+ R 000c 4 0[0-9a-f]0071c5$', log, re.M):
        raise ValueError('Missing RV530 indexed ID')
    if not re.search(r'^pt-x1600 \d+ W 0714 4 (?!00000000)[0-9a-f]{8}$', log, re.M):
        raise ValueError('Guest has not submitted commands')
    reports = [dict(re.findall(r'(\w+)=(\d+)', line)) for line in log.splitlines()
               if line.startswith('pt-ring ')]
    if not any(int(r.get('packets', 0)) and int(r.get('writes', 0)) for r in reports):
        raise ValueError('No packet execution with writeback')
    if any(r.get(k) != '0' for r in reports for k in ('refused', 'faults', 'failed')):
        raise ValueError('Optics reported command or translation failure')
    return 'getPixelInformation() result:' not in log and 'set_display_mode_and_vram failed' not in log


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--primary', action='store_true')
    args = parser.parse_args()
    try:
        mode = check(args.log.read_text(errors='replace'), args.primary)
    except ValueError as exc:
        raise SystemExit(str(exc))
    print('PASS: controller, both framebuffer services, accelerator, ring submission')
    if not mode:
        raise SystemExit('FAIL: ATI rejected display mode initialization')
    print('No display mode failure logged. Run guest-gpu in the GUI to test acceleration.')
