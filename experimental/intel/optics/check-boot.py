"""Check ATI driver startup and optional host Metal activity in a boot-snow.sh trace."""
import argparse
import json
from pathlib import Path
import re


def boot_clocks(log):
    """Decode the first driver reads, excluding the EFI writes."""
    clocks = {}
    index = None
    for op, reg, size, value in re.findall(
            r'^pt-x1600 [0-9]+ ([RW]) (0008|000c) ([124]) ([a-f0-9]{8})$', log, re.M):
        word = int(value, 16)
        if reg == '0008' and op == 'W':
            index = word & 0xff
        elif reg == '000c' and op == 'R' and size == '4' and index in (0, 4):
            feedback = ((word >> 5) & 255) | 1
            reference = ((word >> 2) & 7) + 1
            post = 2
            if index == 0:
                post += ((word >> 16) & 15) + ((word >> 20) & 15)
            clocks.setdefault(index, 27000 * (feedback + 1) // reference // post)
    return clocks


def check_metal(log):
    active = False
    for line in log.splitlines():
        if not line.startswith('pt-metal '):
            continue
        try:
            status = json.loads(line[len('pt-metal '):])
        except json.JSONDecodeError as exc:
            raise ValueError('Malformed Metal report') from exc
        if not isinstance(status, dict) or not isinstance(status.get('metrics'), dict):
            raise ValueError('Malformed Metal report')
        metrics = status['metrics']
        for key in ('draws', 'passes', 'batches', 'gpuNS', 'unsupported'):
            value = metrics.get(key)
            if value is not None and (type(value) is not int or value < 0):
                raise ValueError(f'Invalid Metal counter {key}')
        if status.get('state') != 'ready' or metrics.get('unsupported') != 0:
            raise ValueError('Metal reported failure or unsupported work')
        if all((metrics.get(k) or 0) > 0 for k in ('draws', 'passes', 'batches', 'gpuNS')):
            active = True
    if not active:
        raise ValueError('No timed Metal draw activity')


def check(log, primary=False, metal=False):
    primary = primary or metal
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
        clocks = boot_clocks(log)
        if clocks != {0: 486000, 4: 405000}:
            raise ValueError(f'Unexpected RV530 system or memory clocks in kHz: {clocks}')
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
    # Register tracing stops after 8192 accesses, but the frontend
    # can still report a later refusal while opening installer menus.
    if 'optics-frontend: draw refused' in log:
        raise ValueError('Optics reported a refused draw')
    reports = [dict(re.findall(r'(\w+)=(\d+)', line)) for line in log.splitlines()
               if line.startswith('pt-ring ')]
    if not any(int(r.get('packets', 0)) and int(r.get('writes', 0)) for r in reports):
        raise ValueError('No packet execution with writeback')
    if any(r.get(k) != '0' for r in reports for k in ('refused', 'faults', 'failed')):
        raise ValueError('Optics reported command or translation failure')
    if primary and not any(int(r.get('draws', 0)) for r in reports):
        raise ValueError('No completed primary display draw')
    if metal:
        check_metal(log)
    return 'getPixelInformation() result:' not in log and 'set_display_mode_and_vram failed' not in log


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--primary', action='store_true')
    parser.add_argument('--metal', action='store_true', help='require primary display and timed Metal draws')
    args = parser.parse_args()
    try:
        mode = check(args.log.read_text(errors='replace'), args.primary, args.metal)
    except ValueError as exc:
        raise SystemExit(str(exc))
    print('PASS: controller, both framebuffer services, accelerator, ring submission')
    if not mode:
        raise SystemExit('FAIL: ATI rejected display mode initialization')
    if args.metal:
        print('PASS: host Metal draw activity with GPU time')
    print('No display mode failure logged. Run guest-gpu in the GUI to test acceleration.')
