"""Check ATI driver startup and optional host Metal activity in a boot-snow.sh trace."""
import argparse
import json
from pathlib import Path
import re
from statistics import median


def check_interaction(log, motion):
    """Validate one complete probe before reporting times to guest pixels."""
    lines = [line for line in log.splitlines() if line.startswith('INTERACTION ')]
    bars = re.findall(r'^INTERACTION menu bar at ([0-9]+(?:\.[0-9]+)?)s$', log, re.M)
    if len(bars) != 1 or 'INTERACTION FAIL' in log or lines[-1] != 'INTERACTION PASS 16 open/close pairs':
        raise ValueError('Missing or incomplete Apple menu trial')
    records = iter(line for line in lines if not line.startswith(
        ('INTERACTION menu bar ', 'INTERACTION notifications', 'INTERACTION polling')))
    times = []
    for index in range(1, 33):
        opening = index % 2 == 1
        if motion and opening:
            sweep = re.fullmatch(r'INTERACTION sweep (\d+) intermediate positions, arrived at (-?\d+),(-?\d+)',
                                 next(records, ''))
            if not sweep or int(sweep[1]) < 6 or abs(int(sweep[2]) - 22) > 3 or abs(int(sweep[3]) - 6) > 3:
                raise ValueError(f'Invalid cursor sweep before transition {index}')
        action = 'open' if opening else 'close'
        entry = re.fullmatch(rf'INTERACTION {index} {action} ([0-9]+\.[0-9]+) ms', next(records, ''))
        if not entry or not 0 < float(entry[1]) <= 4000:
            raise ValueError(f'Invalid Apple menu transition {index}')
        times.append(float(entry[1]))
    if list(records) != ['INTERACTION PASS 16 open/close pairs']:
        raise ValueError('Unexpected extra Apple menu records')
    return float(bars[0]), times


def check_platform(log):
    """Require EFI record delivery and flag any observed crash reporter."""
    for key in ('FSBFrequency', 'system-id', 'Model'):
        if not re.search(r'^DataHub: ' + re.escape(key) + r'$', log, re.M):
            raise ValueError(f'Missing EFI Data Hub record {key}')
    samples = re.findall(r'^Startup processes observed: (.+)$', log, re.M)
    if 'Registering: IOService:/AppleACPIPlatformExpert/bios/AppleSMBIOS' not in log:
        raise ValueError('AppleSMBIOS did not register')
    if not samples:
        raise ValueError('Missing startup process samples')
    if any('ReportCrash' in sample.split(', ') for sample in samples):
        raise ValueError('ReportCrash observed during startup, inspect guest crash logs')


def check_audio(log):
    """Check registration and driver warnings. No inference about audible output."""
    for marker in ('AppleUSBAudioDevice/AppleUSBAudioEngine', '/AppleUSBAudioStream'):
        if marker not in log:
            raise ValueError('USB audio engine or stream missing')
    for marker in ('clock_get_uptime () value changed radically', '::clipIfNecessary() - Error',
                   'usb-audio: output overrun', 'Could not set samplerate'):
        if marker in log:
            raise ValueError('Audio timing warning: ' + marker)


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


def check(log, primary=False, metal=False, desktop=False):
    primary = primary or metal or desktop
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
        if desktop and not {'Finder', 'Dock'} <= set(samples[-1].split(', ')):
            raise ValueError('Finder and Dock must both be present in the final sample')
        primary_address = re.search(r'^pt-x1600 \d+ W 6110 4 ([a-f0-9]{8})$', log, re.M)
        darwin = re.search(r'^Framebuffer base=(0x[0-9a-f]+) (?:stride=4096 size=1024x768|stride=5120 size=1280x800|stride=6400 size=1600x900|stride=7680 size=1920x1080) depth=32$', log, re.M)
        if not primary_address or not darwin or int(primary_address[1], 16) != int(darwin[1], 16):
            raise ValueError('EFI and Darwin framebuffer mismatch')
    if not re.search(r'^pt-x1600 \d+ R 000c 4 0[0-9a-f]0071c5$', log, re.M):
        raise ValueError('Missing RV530 indexed ID')
    if not re.search(r'^pt-x1600 \d+ W 0714 4 (?!00000000)[0-9a-f]{8}$', log, re.M):
        raise ValueError('Guest has not submitted commands')
    check_ring(log, primary, metal)
    return 'getPixelInformation() result:' not in log and 'set_display_mode_and_vram failed' not in log


def check_native_audio(log):
    markers = ['PASS Finder, Dock, WindowServer, loginwindow, SystemUIServer and color framebuffer ',
               '  requested /usr/bin/afplay\n', 'PASS guest afplay and nonzero USB PCM\n']
    pos = 0
    for marker in markers:
        at = log.find(marker, pos)
        if at < 0:
            raise ValueError('Missing desktop or completed guest audio playback')
        pos = at + len(marker)
    if re.search(r'^(FAIL |Stop after |Guest panic)', log, re.M):
        raise ValueError('Guest reported failure')
    streams = re.findall(r'^USB audio config=1 starts=(\d+) packets=(\d+) frames=(\d+) nonzero=(\d+)$',
                         log[pos:], re.M)
    if len(streams) != 1:
        raise ValueError('Expected one configured USB audio report')
    starts, packets, frames, nonzero = map(int, streams[0])
    if not starts or not 100 <= nonzero <= frames <= packets * 45:
        raise ValueError('Silent or inconsistent USB audio report')
    return frames, nonzero


def check_native_halo(log, pixels):
    """Verify this installed game's launch fixture. No timedemo score is implied."""
    events = [r'Native panel 1600x900$', r'PASS Finder, Dock, WindowServer, loginwindow, SystemUIServer and color framebuffer ',
              r'Guest process Halo pid=[1-9]\d*$', r'Selecting Run Time Demo$',
              r'Confirmed Run Time Demo, clicking OK$', r'Halo observation complete, audio frames=(\d+) nonzero=(\d+)$']
    pos = 0
    for event in events:
        match = re.compile('^' + event, re.M).search(log, pos)
        if not match:
            raise ValueError('Incomplete Halo launch sequence')
        pos = match.end()
    frames, audible = map(int, match.groups())
    if not 44100 <= audible <= frames:
        raise ValueError('Insufficient guest audio during launch')
    if re.search(r'^(FAIL |Budget exhausted|Stop after |Guest panic|Halo exited)', log, re.M):
        raise ValueError('Guest launch failed')
    tail = log[pos:]
    returned = 'Halo returned from fullscreen after timedemo completion\n' in log[:pos]
    fullscreen_regs = [('6120', '340'), ('6134', '320'), ('6138', '258'), ('22c', '68')]
    desktop_regs = [('6120', '640'), ('6134', '640'), ('6138', '384'), ('22c', 'c8')]
    got_regs = [(reg, re.findall(r'^Display ' + reg + r'=(.*)$', tail, re.M)) for reg, _ in fullscreen_regs]
    fs_ok = all(vals == [want] for (_, vals), (_, want) in zip(got_regs, fullscreen_regs))
    desk_ok = returned and all(vals == [want] for (_, vals), (_, want) in zip(got_regs, desktop_regs))
    if not (fs_ok or desk_ok):
        raise ValueError('Unexpected fullscreen geometry')
    if re.findall(r'^Captured (.*)$', tail, re.M) != ['800x600 pitch=832'] or len(pixels) != 800*600*4:
        raise ValueError('Expected a tightly packed 800x600 capture')
    # Ignore alpha and the border. A stale solid blue or black frame is not evidence of rendering.
    colors = {pixels[i:i+3] for y in range(32, 568, 4)
              for i in range(4*(800*y+32), 4*(800*y+768), 16)}
    if len(colors) < 32:
        raise ValueError('Fullscreen capture appears blank')
    if not re.search(r'^Optics probes=.* timeouts=0$', tail, re.M):
        raise ValueError('Missing or stalled renderer')
    check_ring(tail, True, True)


def check_native_gpu(log, shutdown=False):
    # Older primary builds only had 1024x768 and emitted no mode line.
    panels = re.findall(r'^Native panel (.*)$', log, re.M)
    if panels:
        if len(panels) != 1 or panels[0] not in ('1024x768', '1280x800', '1600x900', '1920x1080'):
            raise ValueError('Ambiguous or unsupported panel')
        width, height = map(int, panels[0].split('x'))
        registers = {key: int(value, 16) for key, value in
                     re.findall(r'^Display (\w+)=([0-9a-f]+)$', log, re.M)}
        if (registers.get('6120'), registers.get('6134'), registers.get('6138'),
                registers.get('22c')) != (width, width, height, width // 8):
            raise ValueError('Guest surface or scanout pitch differs from selected panel')
    if not re.search(r'^PASS Finder, Dock, WindowServer, loginwindow, SystemUIServer and color framebuffer ', log, re.M):
        raise ValueError('Missing native desktop')
    if re.findall(r'^Guest GPU (\d+) ', log, re.M) != list('123456'):
        raise ValueError('Incomplete Quartz Extreme, OpenGL or Core Image checks')
    if not re.search(r'^Optics probes=.* timeouts=0$', log, re.M) or 'Stop after ' in log:
        raise ValueError('Incomplete or stalled native GPU run')
    if 'optics-frontend: VRAM watch ' in log:
        raise ValueError('Failed VRAM tracking in native renderer')
    if shutdown:
        events = ['Guest GPU 6 ', 'Guest requested ACPI power off', 'PASS guest shutdown via PM1a S5']
        offset = 0
        for event in events:
            at = log.find(event, offset)
            if at < 0:
                raise ValueError('Missing ordered guest shutdown after graphics check')
            offset = at + len(event)
        if re.findall(r'^AHCI commands=\d+ failures=(\d+) ', log, re.M) != ['0']:
            raise ValueError('Missing or failed storage completion at power off')
    check_ring(log, True, True)


def check_ring(log, primary, metal):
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



if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--shutdown', action='store_true', help='require guest S5 after --native-gpu')
    parser.add_argument('--native-audio', action='store_true', help='verify independent --check-audio log')
    parser.add_argument('--native-halo', type=Path, metavar='BGRA', help='verify Halo fullscreen launch with its raw capture')
    parser.add_argument('--native-gpu', action='store_true', help='verify independent --check-gpu log')
    parser.add_argument('--primary', action='store_true')
    parser.add_argument('--metal', action='store_true', help='require primary display and timed Metal draws')
    parser.add_argument('--audio', action='store_true', help='require USB audio registration without timing errors')
    parser.add_argument('--desktop', action='store_true', help='require primary ATI display, Finder and Dock')
    parser.add_argument('--interaction', choices=['stationary', 'motion'],
                        help='validate all Apple menu clicks and report guest pixel timings')
    parser.add_argument('--platform', action='store_true',
                        help='require EFI identity records and no sampled ReportCrash process')
    args = parser.parse_args()
    try:
        log = args.log.read_text(errors='replace')
        if args.shutdown and not args.native_gpu:
            parser.error('--shutdown requires --native-gpu')
        if args.native_halo:
            if args.native_audio or args.native_gpu or args.interaction or args.platform or args.audio or args.primary or args.metal or args.desktop:
                parser.error('--native-halo checks only the launch log and capture')
            with args.native_halo.open('rb') as capture:
                check_native_halo(log, capture.read(800*600*4+1))
            print('PASS Halo entered 800x600 fullscreen with guest audio and a nonblank Metal capture')
            raise SystemExit(0)
        if args.native_audio:
            if args.native_gpu or args.interaction or args.platform or args.audio or args.primary or args.metal or args.desktop:
                parser.error('--native-audio checks only the guest playback log')
            frames, nonzero = check_native_audio(log)
            print(f'PASS native afplay delivered {frames} frames, {nonzero} nonzero')
            raise SystemExit(0)
        if args.native_gpu:
            if args.interaction or args.platform or args.audio:
                parser.error('legacy probes cannot be combined with --native-gpu')
            check_native_gpu(log, args.shutdown)
            print('PASS native Quartz Extreme, OpenGL and Core Image readbacks with timed Metal draws')
            raise SystemExit(0)
        if args.interaction:
            args.desktop = True
        mode = check(log, args.primary, args.metal, args.desktop)
        if args.interaction:
            bar, times = check_interaction(log, args.interaction == 'motion')
            print(f'PASS 32 {args.interaction} clicks, menu bar at {bar:.2f} s, first open {times[0]:.2f} ms, '
                  f'repeat medians {median(times[2::2]):.2f} ms open and {median(times[3::2]):.2f} ms close')
        if args.platform:
            check_platform(log)
            print('PASS: EFI platform records delivered, no ReportCrash in startup samples')
        if args.audio:
            check_audio(log)
            print('PASS: USB audio driver and stream registered without logged timing errors')
    except ValueError as exc:
        raise SystemExit(str(exc))
    print('PASS: controller, both framebuffer services, accelerator, ring submission')
    if not mode:
        raise SystemExit('FAIL: ATI rejected display mode initialization')
    if args.desktop:
        print('PASS: observed Finder and Dock with WindowServer')
    if args.metal:
        print('PASS: host Metal draw activity with GPU time')
    print('No display mode failure logged. Run guest-gpu in the GUI to test acceleration.')
