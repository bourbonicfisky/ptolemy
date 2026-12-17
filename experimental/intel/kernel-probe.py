"""QMP diagnostics for Snow Leopard 10A433 under UTM QEMU."""
from collections import deque
from contextlib import ExitStack, suppress
import json
import os
from pathlib import Path
import re
import select
import subprocess
import sys
import time
import tempfile
import scanout
import base64
from snow_clip import Clipboard
from snow_drop import Drops
from guest_web import vm_proxy
from network import NetworkTest, network_args
from vm_storage import require_nonboot, target_args

BANNER = "Darwin Kernel Version 10.0.0: Fri Jul 31 22:46:25 PDT 2009; root:xnu-1456.1.25~1/RELEASE_X86_64"
# nm -arch x86_64 mach_kernel. This XNU build uses fixed virtual addresses.
CSWTIME = 0xffffff8000679b54
TICK = 0xffffff8000679b58
CATALOGUE = 0xffffff8000697c40
ROOTVNODE = 0xffffff8000687910
PE_STATE = 0xffffff8000698b80
ALLPROC = 0xffffff80006955b0
PROC_NAME = 0x2bc  # _proc_name in the same x86_64 kernel
STARTUP_TASKS = {b'Finder', b'Dock', b'Terminal', b'WindowServer', b'LCA', b'fontd', b'ReportCrash', b'Mac OS X Install'}


def sample_cpu(pid, elapsed):
    # Darwin ps reports cumulative CPU time, recent utilization (100% per
    # logical CPU) and resident KiB. Never include guest command arguments.
    result = subprocess.run(['/bin/ps', '-o', 'time=,pcpu=,rss=', '-p', str(pid)],
                            capture_output=True, text=True)
    if result.returncode == 0 and result.stdout.strip():
        print('CPU_SAMPLE', round(elapsed, 2), result.stdout.strip(), flush=True)


class GameDiskProbe:
    """Developer capture only. Keep aggregate counters, never disk paths."""
    fields = ('rd_bytes', 'rd_operations', 'rd_total_time_ns',
              'wr_bytes', 'wr_operations', 'wr_total_time_ns',
              'flush_operations', 'flush_total_time_ns')

    def __init__(self, folder):
        self.folder = folder
        self.next_poll = 0
        self.start = None

    def poll(self, monitor, now):
        if now < self.next_poll:
            return
        self.next_poll = now + .25
        try:
            if (self.folder / 'end.log').exists():
                self.next_poll = float('inf')
                return
            if self.start is None:
                tab = self.folder / 'scanout.tsv'
                if not tab.exists() or not tab.stat().st_size:
                    return
                self.start = now
            blocks = monitor.command('query-blockstats')
            totals = [sum(d['stats'][key] for d in blocks) for key in self.fields]
            with (self.folder / 'disk.tsv').open('a') as out:
                print(round((now - self.start) * 1000), *totals, sep='\t', file=out)
        except (OSError, ValueError, KeyError, TypeError):
            # Optional diagnostics should never abort an interactive boot.
            self.next_poll = float('inf')
            print('Game disk counters unavailable', file=sys.stderr)


def start_guest(args, descriptors=()):
    options = dict(stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    source = os.environ.get('PT_OSK_FILE')
    if not source:
        return subprocess.Popen(args, pass_fds=descriptors, **options)
    # Keep the value out of the command line, environment and temporary files.
    with open(source, 'rb') as stream:
        key = stream.read(67)
    if key.endswith(b'\n'):
        key = key[:-1].removesuffix(b'\r')
    if len(key) != 64 or any(c < 32 or c > 126 or c in (34, 92) for c in key):
        raise SystemExit("Invalid PT_OSK_FILE format")
    reader, writer = os.pipe()
    try:
        with os.fdopen(writer, 'wb') as config:
            config.write(b'[device]\n  driver = "isa-applesmc"\n  osk = "' + key + b'"\n')
        return subprocess.Popen([*args, '-readconfig', f'/dev/fd/{reader}'],
                                pass_fds=(reader, *descriptors), **options)
    finally:
        os.close(reader)


class Monitor:
    def __init__(self, guest):
        self.guest = guest
        self.buffer = b""
        if 'QMP' not in self.receive(timeout=30):
            raise ValueError("Missing QMP greeting")
        self.command('qmp_capabilities')

    def receive(self, timeout=6):
        deadline = time.monotonic() + timeout
        while b'\n' not in self.buffer:
            if not select.select([self.guest.stdout], [], [], max(0, deadline-time.monotonic()))[0]:
                raise TimeoutError("QMP did not respond")
            block = os.read(self.guest.stdout.fileno(), 65536)
            if not block:
                raise EOFError("QEMU closed the monitor")
            self.buffer += block
        line, self.buffer = self.buffer.split(b'\n', 1)
        return json.loads(line)

    def command(self, name, **arguments):
        self.guest.stdin.write(json.dumps(dict(execute=name, arguments=arguments)).encode()+b'\n')
        self.guest.stdin.flush()
        while True:
            reply = self.receive()
            if 'error' in reply:
                raise ValueError(reply['error'])
            if 'return' in reply:
                return reply['return']

    def read(self, address, width):
        text = self.command('human-monitor-command', **{'command-line': f'x /1{width}x {address:#x}', 'cpu-index': 0})
        value = re.search(r':\s+(0x[0-9a-fA-F]+)', text)
        return int(value[1], 16) if value else None

    def startup_tasks(self):
        # A live list may change while sampled. Only report observed names.
        address = self.read(ALLPROC, 'g')
        seen, names = set(), set()
        while address and address not in seen and len(seen) < 128:
            if not 0xffffff8000000000 <= address < 0xffffff8100000000:
                break
            seen.add(address)
            text = self.command('human-monitor-command', **{
                'command-line': f'x /2gx {address + PROC_NAME:#x}', 'cpu-index': 0})
            words = re.findall(r'0x[0-9a-fA-F]{16}\b', text)
            name = b''.join(int(w, 16).to_bytes(8, 'little') for w in words).split(b'\0')[0]
            if name in STARTUP_TASKS:
                names.add(name.decode('ascii'))
            address = self.read(address, 'g')
        return sorted(names)


KEYS = set(b"""ret kp_enter tab spc esc left right up down home end pgup pgdn backspace delete
    equal minus bracket_right bracket_left apostrophe semicolon backslash
    comma slash dot grave_accent""".split())
KEYS.update(bytes([c]) for c in b'abcdefghijklmnopqrstuvwxyz0123456789')


PRINTABLE = KEYS - set(b'ret kp_enter tab esc left right up down home end pgup pgdn backspace delete'.split())


def select_tablet(monitor):
    mice = monitor.command('query-mice')
    tablet = next((m for m in mice if m['absolute']), None)
    if not tablet:
        return False
    if not tablet['current']:
        monitor.command('human-monitor-command', **{'command-line': f"mouse_set {int(tablet['index'])}"})
        return any(m['absolute'] and m['current'] for m in monitor.command('query-mice'))
    return True


def send_input(monitor, line):
    fields = line.split()
    if fields == [b'force-quit-dialog']:
        monitor.command('send-key', keys=[dict(type='qcode', data=k) for k in ('meta_l', 'alt', 'esc')])
    elif len(fields) == 2 and fields[0] in (b'press', b'release') and (fields[1] in KEYS or fields[1] == b'shift'):
        key = dict(type='qcode', data=fields[1].decode())
        monitor.command('input-send-event', events=[
            dict(type='key', data=dict(key=key, down=fields[0] == b'press'))])
    elif fields[:1] == [b'type']:
        # Timed paste messages carry one printable physical key at a time.
        if (len(fields) == 2 or (len(fields) == 3 and fields[1] == b'shift')) and fields[-1] in PRINTABLE:
            monitor.command('send-key', keys=[dict(type='qcode', data=k.decode()) for k in fields[1:]],
                            **{'hold-time': 40})
    elif fields[:1] == [b'key']:
        modified = len(fields) == 3 and (fields[1] == b'shift' or
            (fields[1] == b'meta_l' and fields[2] in (b'c', b'v', b'x')))
        if (len(fields) == 2 or modified) and fields[-1] in KEYS:
            monitor.command('send-key', keys=[dict(type='qcode', data=k.decode()) for k in fields[1:]])
    elif len(fields) == 3 and fields[0] in (b'move', b'down', b'up', b'rightdown', b'rightup', b'wheelup', b'wheeldown'):
        if not all(v.isdigit() and len(v) <= 5 and int(v) <= 32767 for v in fields[1:]):
            return
        events = [dict(type='abs', data=dict(axis=axis, value=int(v)))
                  for axis, v in zip(('x', 'y'), fields[1:])]
        action = fields[0]
        if action.startswith(b'wheel'):
            button = 'wheel-up' if action == b'wheelup' else 'wheel-down'
            events.extend(dict(type='btn', data=dict(button=button, down=down))
                          for down in (True, False))
        elif action != b'move':
            button = 'right' if action.startswith(b'right') else 'left'
            events.append(dict(type='btn', data=dict(button=button, down=action.endswith(b'down'))))
        monitor.command('input-send-event', events=events)


def screen_options():
    return {'device': 'rv530'} if os.environ.get('PT_RV_BOOT') == '1' else {}


def notification_pipe(stack):
    # Pixel ownership stays in the shared slot. The pipe only signals that
    # the guest has published it, and neither process may wait on the other.
    r, w = os.pipe()
    ready = stack.enter_context(os.fdopen(r, 'rb', buffering=0))
    notify = stack.enter_context(os.fdopen(w, 'wb', buffering=0))
    os.set_blocking(r, False)
    os.set_blocking(w, False)
    return ready, notify


def attach_scanout(args, stream, cursor=False):
    # Only bundled X1600 builds implement this private transport.
    slot = next(i for i, arg in enumerate(args) if arg.startswith('pt-optics-x1600-trace,'))
    resolution = os.environ.get('PT_RESOLUTION') or '1024x768'
    if resolution not in ('1024x768', '1280x800', '1600x900', '1920x1080'):
        raise ValueError('Unsupported Optics panel size')
    width, height = map(int, resolution.split('x'))
    stream.truncate(4096 + width * height * 4 + (64 * 64 * 4 if cursor else 0))
    args[slot] += f',frame-fd={stream.fileno()}'


def coalesced(lines):
    # Never coalesce across a button, wheel, key or clipboard operation.
    for i, line in enumerate(lines):
        if line.startswith(b'move ') and i + 1 < len(lines) and lines[i + 1].startswith(b'move '):
            continue
        yield line


class Display:
    def __init__(self, work, clip, scan=None, pointer=None, ready=None):
        self.clip = clip
        self.drops = Drops(work, self.notify, clip)
        self.stage = work / 'update.ppm'
        self.frame = work / 'preview.ppm'
        self.pending = b''
        self.scan = scan
        self.next_tablet_check = 0
        self.next_frame = 0
        command = [work / 'display', self.frame]
        if scan:
            command.append(str(scan.fileno()))
        if pointer:
            command.append(str(pointer.fileno()))
        if ready:
            command.append(str(ready.fileno()))
        self.proc = subprocess.Popen(command, stdout=subprocess.PIPE,
                                     pass_fds=tuple(f.fileno() for f in (scan, pointer, ready) if f))
        os.set_blocking(self.proc.stdout.fileno(), False)

    def notify(self, op, data):
        if isinstance(data, bytes):
            data = data.decode('utf-8', errors='replace')
        path = self.frame.parent / 'exchange.json'
        tmp = path.with_suffix('.tmp')
        tmp.write_text(json.dumps([op, data]))
        tmp.replace(path)

    def update(self, monitor):
        self.drops.poll(monitor)
        status = self.proc.poll()
        if status is not None:
            if status == 0 and os.environ.get('PT_LAUNCHER') == '1':
                raise SystemExit(0)
            raise SystemExit('Preview closed before observation finished')
        # Drain large base64 paste events without waiting one frame per read.
        while len(self.pending) < 2*1024*1024:
            chunk = self.proc.stdout.read(65536)
            if not chunk:
                break
            self.pending += chunk
        *lines, self.pending = self.pending.split(b'\n')
        if len(self.pending) >= 2*1024*1024:
            self.pending = b''
            self.notify('error', 'Display message too large')
        now = time.monotonic()
        if now >= self.next_tablet_check and any(
                line.startswith((b'move ', b'down ', b'up ', b'right', b'wheel')) for line in lines):
            self.next_tablet_check = now + (2 if select_tablet(monitor) else 0.1)
        for line in coalesced(lines):
            if line.startswith((b'drop ', b'insert ')):
                op, payload = line.split(b' ', 1)
                self.drops.submit([Path(p) for p in json.loads(payload)], insert=op == b'insert')
            elif line == b'disconnect':
                self.drops.disconnect(monitor)
            elif self.clip and line.startswith(b'paste '):
                token, data = line[6:].split(b' ', 1)
                self.clip.request('paste', base64.b64decode(data), token)
            elif self.clip and line in (b'copy', b'cut'):
                self.clip.request(line.decode())
            else:
                send_input(monitor, line)
        if self.scan or (self.clip and self.clip.pending_op) or now < self.next_frame:
            return
        self.next_frame = now + 1 / 20
        if not (self.frame.parent / 'offset').exists() and not self.frame.exists():
            monitor.command('screendump', filename=str(self.stage.absolute()), **screen_options())
            self.stage.replace(self.frame)

    def close(self):
        self.proc.terminate()
        try:
            self.proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        self.proc.stdout.close()
        self.drops.close()


def hardware_report(log, framebuffer):
    # Report observed driver start messages only. These do not establish
    # a working network link, keyboard input or a responsive desktop.
    items = []
    for pattern, label in (
            ('Started cpu 1 (lapic id ', 'second CPU'),
            ('AppleAHCI::start(', 'AHCI'),
            ('AppleUSBOHCI::start(', 'OHCI'),
            ('IOUSBCompositeDriver::start(QEMU USB Keyboard)', 'USB keyboard'),
            ('IOUSBCompositeDriver::start(QEMU USB Tablet)', 'USB tablet'),
            ('AppleIntel8254XEthernet::start(', 'Intel 8254X Ethernet')):
        if any(pattern in line and 'failed' not in line.lower() for line in log.splitlines()):
            items.append(label)
    print('Darwin startup markers:', ', '.join(items) or 'none')
    if framebuffer and os.environ.get('PT_RESOLUTION'):
        actual = f'{framebuffer[2]}x{framebuffer[3]}'
        if actual != os.environ['PT_RESOLUTION']:
            print(f'Warning: Darwin selected {actual} instead of the requested mode')


def observation_seconds(preview):
    value = os.environ.get('PT_OBSERVE_SECONDS')
    if value is None:
        if preview and (os.environ.get('PT_TARGET') or os.environ.get('PT_NEW_DISK_GIB')
                        or os.environ.get('PT_LAUNCHER') == '1'):
            return None
        return 600 if preview else 90
    if not value.isdecimal() or not 3 <= int(value) <= 600:
        raise SystemExit("PT_OBSERVE_SECONDS must be 3 through 600")
    return int(value)


def monitor_closed(guest, duration):
    # A failed buffered write can be retried by Popen.__exit__ and obscure
    # the original shutdown status. Retire the pipe once, before unwinding.
    with suppress(BrokenPipeError):
        guest.stdin.close()
    status = guest.wait(timeout=4)
    if status:
        raise SystemExit(f'QMP disconnected and QEMU exited with status {status}')
    if duration is not None:
        raise SystemExit('Guest exited before timed observation finished')


def shell_countdown(log):
    # Only advance the first two ticks of the bundled OVMF shell. A partial
    # prompt or later output must never cause a keystroke in boot.efi or macOS.
    if len(log) > 8192 or 'UEFI Interactive Shell' not in log:
        return False
    plain = re.sub(r'\x1b\[[0-9;=]*[A-Za-z]', '', log)
    return re.search(r'Press ESC in [54] seconds to skip startup\.nsh or any other key to continue\.\Z',
                     plain) is not None


def shell_input(stack, args, serial):
    # Firmware listens to the serial console before macOS activates USB HID.
    slot = args.index('-serial')
    if args[slot + 1] != f'file:{serial}':
        raise ValueError('Expected the private serial log')
    rx, tx = os.pipe()
    reader = stack.enter_context(os.fdopen(rx, 'rb', buffering=0))
    writer = stack.enter_context(os.fdopen(tx, 'wb', buffering=0))
    args[slot:slot + 2] = ['-chardev', f'file,id=ptboot,path={serial},input-path=/dev/fd/{rx}',
                           '-serial', 'chardev:ptboot']
    return reader, writer


def main(args):
    work = require_nonboot(Path(args[0]).parent)
    serial = work / 'serial'
    trace = work / 'trace'
    def read(path):
        return path.read_bytes().decode(errors='replace').replace('\r', '') if path.exists() else ''

    samples = deque(maxlen=2)
    framebuffer = None
    screenshot = os.environ.get('PT_SCREENSHOT')
    if screenshot:
        require_nonboot(Path(screenshot).parent)
    if screenshot and Path(screenshot).exists():
        raise SystemExit("PT_SCREENSHOT must name a new file")
    preview = os.environ.get('PT_WINDOW') == '1'
    advance_shell = (preview and os.environ.get('PT_SNOW_QUIET') == '1'
                     and os.environ.get('PT_SNAPSHOT') == '1' and bool(os.environ.get('PT_TARGET')))
    duration = observation_seconds(preview)
    if duration is None:
        print('Interactive target session. Shut down the guest before closing the window.', flush=True)
    pointer_test = os.environ.get('PT_POINTER_TEST') == '1'
    moved = False
    next_sample = 0
    display = None
    next_probe = 0
    disk_probe = None
    if (preview and os.environ.get('PT_GAME_MODE') and os.environ.get('PT_GAME_OUTPUT')
            and os.environ.get('PT_LAUNCHER', '0') == '0' and os.environ.get('PT_GAME_DISK') == '1'):
        disk_probe = GameDiskProbe(Path(os.environ['PT_GAME_OUTPUT']))
    direct = scanout.configure(args, work)
    verified = False
    net_test = os.environ.get('PT_NET_TEST') == '1'
    if net_test and duration is None:
        raise SystemExit('PT_NET_TEST needs a finite observation period')
    with ExitStack() as stack:
        peer = NetworkTest() if net_test else None
        if peer:
            stack.callback(peer.close)
        devices = network_args(peer.child if peer else None)
        stack.enter_context(vm_proxy())
        descriptors = (peer.child.fileno(),) if peer else ()
        clip = None
        if preview and os.environ.get('PT_CLIPBOARD') == '1':
            def deliver(op, data):
                if op == 'marked':
                    send_input(monitor, b'key meta_l c' if data == 'copy' else b'key meta_l x')
                else:
                    display.notify(op, data)
            clip = Clipboard(deliver)
            stack.callback(clip.close)
            devices += clip.args()
            descriptors += (clip.child.fileno(),)
        scan = pointer = reader = ready = notify = None
        if preview and os.environ.get('PT_SHARED_SCANOUT') == '1' and screen_options():
            scan = stack.enter_context(tempfile.TemporaryFile(dir=work))
            attach_scanout(args, scan, cursor=os.environ.get('PT_NATIVE_CURSOR') == '1')
            descriptors += (scan.fileno(),)
            if os.environ.get('PT_DIRECT_POINTER') == '1':
                read_fd, write_fd = os.pipe()
                reader = stack.enter_context(os.fdopen(read_fd, 'rb', buffering=0))
                pointer = stack.enter_context(os.fdopen(write_fd, 'wb', buffering=0))
                os.set_blocking(read_fd, False)
                slot = next(i for i, arg in enumerate(args) if arg.startswith('pt-optics-x1600-trace,'))
                args[slot] += f',pointer-fd={read_fd}'
                descriptors += (read_fd,)
                if os.environ.get('PT_FRAME_NOTIFY') == '1':
                    ready, notify = notification_pipe(stack)
                    args[slot] += f',notify-fd={notify.fileno()}'
                    descriptors += (notify.fileno(),)
        if advance_shell:
            shell_reader, shell_writer = shell_input(stack, args, serial)
            descriptors += (shell_reader.fileno(),)
        try:
            drives = target_args(work, stack)
        except (SystemExit, OSError, subprocess.CalledProcessError) as exc:
            if os.environ.get('PT_LAUNCHER') != '1' or os.environ.get('PT_SAVE_CHANGES') != '1':
                raise
            print(exc, file=sys.stderr)
            raise SystemExit(73)
        guest = stack.enter_context(start_guest(args + devices + drives, descriptors))
        if advance_shell:
            shell_reader.close()
        cpu_start = time.monotonic()
        next_cpu = cpu_start if os.environ.get('PT_CPU_SAMPLE') == '1' else None
        try:
            if peer:
                peer.child.close()
            if clip:
                clip.child.close()
            monitor = Monitor(guest)
            if os.environ.get('PT_TRACE_X1600') == '1':
                cards = [d for bus in monitor.command('query-pci') for d in bus['devices']
                         if d['id']['vendor'] == 0x1002 and d['id']['device'] == 0x71c5]
                if len(cards) != 1:
                    raise RuntimeError('Expected one X1600 diagnostic device')
                print('Diagnostic X1600 at PCI slot', cards[0]['slot'], flush=True)
            if preview:
                display = Display(work, clip, scan, pointer, ready)
                if ready:
                    ready.close()
                    notify.close()
                if pointer:
                    reader.close()
                    pointer.close()
                    next_tablet = 0
            deadline = time.monotonic() + 90
            started = None
            while time.monotonic() < deadline:
                if display and guest.poll() is None:
                    if disk_probe is not None:
                        disk_probe.poll(monitor, time.monotonic())
                    if clip:
                        # Wait for successive chunks without capturing a frame per packet.
                        until = time.monotonic() + 0.025
                        clip.poll()
                        while clip.pending_op and time.monotonic() < until:
                            if not select.select([clip.socket], [], [], 0.005)[0]:
                                break
                            clip.poll()
                    if pointer and time.monotonic() >= next_tablet:
                        next_tablet = time.monotonic() + (2 if select_tablet(monitor) else 0.25)
                    display.update(monitor)
                    if time.monotonic() < next_probe:
                        if not (clip and clip.pending_op):
                            # Wake immediately for input, independently of the presentation clock.
                            wake = [display.proc.stdout]
                            if clip and clip.transfer:
                                wake.append(clip.socket)
                            select.select(wake, [], [], 0.016)
                        continue
                    next_probe = time.monotonic() + (1 if started else 0.25)
                if peer:
                    peer.poll()
                if next_cpu is not None and time.monotonic() >= next_cpu:
                    now = time.monotonic()
                    sample_cpu(guest.pid, now - cpu_start)
                    next_cpu = now + 5
                log = read(serial)
                if guest.poll() is not None or 'echo %lasterror%' in log or 'panic(cpu' in log:
                    break
                if advance_shell:
                    if started is not None or time.monotonic() - cpu_start > 10 or BANNER in log:
                        advance_shell = False
                    elif shell_countdown(log):
                        advance_shell = False
                        with suppress(BrokenPipeError):
                            shell_writer.write(b' ')
                            print('Requested immediate EFI startup.', flush=True)
                    if not advance_shell:
                        shell_writer.close()
                if display and duration is None and not direct:
                    # The diagnostic process walk can issue 256 synchronous QMP requests.
                    # Interactive sessions need only shutdown/panic detection after boot.
                    if started is not None:
                        continue
                if '[RTCLOCK]' in log and BANNER in log:
                    if started is None:
                        started = time.monotonic()
                        deadline = float('inf') if duration is None else started + duration
                    if framebuffer is None:
                        # PE_state.video on the matching 64-bit release kernel.
                        fields = [monitor.read(PE_STATE + offset, 'g')
                                  for offset in (8, 16, 24, 32, 40)]
                        if None not in fields:
                            framebuffer = tuple(fields)
                            print('Framebuffer base=%#x stride=%d size=%dx%d depth=%d'
                                  % framebuffer, flush=True)
                    if direct and not verified and framebuffer and time.monotonic() - started >= 5:
                        try:
                            verified = scanout.verify(monitor, work, framebuffer)
                            if not verified and time.monotonic() - started >= 15:
                                raise ValueError('Shared framebuffer failed pixel comparison')
                        except (ValueError, OSError) as error:
                            if duration is not None:
                                raise SystemExit(str(error)) from error
                            # Preserve a running interactive installation on a display mismatch.
                            print(f'Keeping QMP preview: {error}', flush=True)
                            direct = False
                    if 'BSD root:' in log and time.monotonic() >= next_sample:
                        tasks = monitor.startup_tasks()
                        print('Startup processes observed:', ', '.join(tasks) or 'none', flush=True)
                        next_sample = time.monotonic() + 15
                    if (pointer_test and not moved and 'QEMU USB Tablet' in log
                            and 'IOUSBHIDDriver::start' in log and select_tablet(monitor)):
                        monitor.command('input-send-event', events=[
                            dict(type='abs', data=dict(axis=axis, value=value))
                            for axis, value in [('x', 16000), ('y', 11000)]])
                        print('Sent tablet motion without clicking.', flush=True)
                        moved = True
                    values = [monitor.read(addr, size) for addr, size in
                              [(CSWTIME,'w'), (TICK,'w'), (CATALOGUE,'g'), (ROOTVNODE,'g')]]
                    if None not in values:
                        samples.append(tuple(values))
                        print('csw=%d tick=%d IOCatalogue=%#x rootvnode=%#x' % tuple(values), flush=True)
                if not display:
                    time.sleep(1 if started else 0.25)
            if screenshot and guest.poll() is None:
                capture = work / 'screen.ppm'
                monitor.command('screendump', filename=str(capture.absolute()), **screen_options())
                with open(screenshot, 'xb') as output:
                    output.write(capture.read_bytes())
        except (EOFError, BrokenPipeError):
            monitor_closed(guest, duration)
        finally:
            if guest.poll() is None:
                guest.terminate()
                try:
                    guest.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    guest.kill()
                    guest.wait()
            if display:
                display.close()
            print(read(trace))
            log = read(serial)
            hardware_report(log, framebuffer)
            print(re.sub(r'\x1b\[[0-9;=]*[A-Za-z]', '', log))
    if os.environ.get('PT_INTERACTION_TEST') == '1' and read(work / 'interaction.ok') != '32':
        raise SystemExit("Apple menu probe did not finish all 32 transitions")
    if 'panic(cpu' in log or 'echo %lasterror%' in log or guest.returncode not in (0, -15, -9):
        raise SystemExit("Boot failure or guest panic")
    if peer:
        if not peer.passed:
            raise SystemExit('Missing isolated DHCP, ARP or ICMP reply')
        print('PASS: isolated IPv4 echo reply with matching payload and checksum')
    if direct and not verified:
        raise SystemExit('Shared framebuffer unverified')
    if duration is None and started and guest.returncode == 0:
        print('Guest exited or restarted. Installation outcome unverified.')
        return
    if len(samples) < 2 or not started or time.monotonic() < deadline:
        raise SystemExit("Incomplete observation or unsupported kernel build")
    csw, tick, catalogue, root = samples[-1]
    if not csw or tick <= samples[-2][1] or not catalogue:
        raise SystemExit("Scheduler or IOKit catalogue check failed")
    # IOCatalogue is allocated before the driver archive is parsed.
    # A blocked startup thread can coexist with a healthy scheduler.
    device = re.search(r'BSD root: ([^,\s]+)', log)
    if not root or not device:
        raise SystemExit("Root filesystem mount not confirmed")
    if 'launchd[1] has started up' not in log:
        raise SystemExit("Root observed but launchd startup not confirmed")
    if framebuffer is None:
        raise SystemExit("Unable to sample Darwin framebuffer")
    base, stride, width, height, depth = framebuffer
    if not base or not width or not height or depth != 32 or stride < width * 4:
        raise SystemExit("No usable 32-bit framebuffer in Darwin")
    if 'DSMOS has arrived' in log:
        print('DSMOS arrival observed.')
    elif 'Waiting for DSMOS' in log:
        print('DSMOS wait observed without a completion message.')
    print(f'PASS: Darwin mounted {device[1]} and started launchd. GUI unverified.')


if __name__ == '__main__':
    main(sys.argv[1:])
