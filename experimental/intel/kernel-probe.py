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
import scanout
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
STARTUP_TASKS = {b'WindowServer', b'LCA', b'fontd', b'ReportCrash', b'Mac OS X Install'}


def sample_cpu(pid, elapsed):
    # Darwin ps reports cumulative CPU time, recent utilization (100% per
    # logical CPU) and resident KiB. Never include guest command arguments.
    result = subprocess.run(['/bin/ps', '-o', 'time=,pcpu=,rss=', '-p', str(pid)],
                            capture_output=True, text=True)
    if result.returncode == 0 and result.stdout.strip():
        print('CPU_SAMPLE', round(elapsed, 2), result.stdout.strip(), flush=True)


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


KEYS = set(b"""ret tab spc esc left right up down home end pgup pgdn backspace delete
    equal minus bracket_right bracket_left apostrophe semicolon backslash
    comma slash dot grave_accent""".split())
KEYS.update(bytes([c]) for c in b'abcdefghijklmnopqrstuvwxyz0123456789')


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
    if fields[:1] == [b'key']:
        if (len(fields) == 2 or (len(fields) == 3 and fields[1] == b'shift')) and fields[-1] in KEYS:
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


class Display:
    def __init__(self, work):
        self.stage = work / 'update.ppm'
        self.frame = work / 'preview.ppm'
        self.pending = b''
        self.proc = subprocess.Popen([work / 'display', self.frame], stdout=subprocess.PIPE)
        os.set_blocking(self.proc.stdout.fileno(), False)

    def update(self, monitor):
        if self.proc.poll() is not None:
            raise SystemExit('Preview closed before observation finished')
        self.pending += self.proc.stdout.read(65536) or b''
        *lines, self.pending = self.pending.split(b'\n')
        if any(not line.startswith(b'key ') for line in lines):
            select_tablet(monitor)
        for i, line in enumerate(lines):
            # Coalesce motion, but preserve the order of button and key events.
            if line.startswith(b'move ') and i + 1 < len(lines) and lines[i+1].startswith(b'move '):
                continue
            send_input(monitor, line)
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
        if preview and (os.environ.get('PT_TARGET') or os.environ.get('PT_NEW_DISK_GIB')):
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
    duration = observation_seconds(preview)
    if duration is None:
        print('Interactive target session. Shut down the guest before closing the window.', flush=True)
    pointer_test = os.environ.get('PT_POINTER_TEST') == '1'
    moved = False
    next_sample = 0
    display = None
    next_probe = 0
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
        guest = stack.enter_context(start_guest(args + devices + target_args(work), descriptors))
        cpu_start = time.monotonic()
        next_cpu = cpu_start if os.environ.get('PT_CPU_SAMPLE') == '1' else None
        try:
            if peer:
                peer.child.close()
            monitor = Monitor(guest)
            if os.environ.get('PT_TRACE_X1600') == '1':
                cards = [d for bus in monitor.command('query-pci') for d in bus['devices']
                         if d['id']['vendor'] == 0x1002 and d['id']['device'] == 0x71c5]
                if len(cards) != 1:
                    raise RuntimeError('Expected one X1600 diagnostic device')
                print('Diagnostic X1600 at PCI slot', cards[0]['slot'], flush=True)
            if preview:
                display = Display(work)
            deadline = time.monotonic() + 90
            started = None
            while time.monotonic() < deadline:
                if display and guest.poll() is None:
                    display.update(monitor)
                    if time.monotonic() < next_probe:
                        time.sleep(0.03 if verified else 0.2)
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
