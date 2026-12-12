"""Bounded QMP diagnostics for Snow Leopard 10A433 under UTM QEMU."""
import json
import os
from pathlib import Path
import re
import select
import subprocess
import sys
import time

BANNER = "Darwin Kernel Version 10.0.0: Fri Jul 31 22:46:25 PDT 2009; root:xnu-1456.1.25~1/RELEASE_X86_64"
# nm -arch x86_64 mach_kernel. This XNU build uses fixed virtual addresses.
CSWTIME = 0xffffff8000679b54
TICK = 0xffffff8000679b58
CATALOGUE = 0xffffff8000697c40
ROOTVNODE = 0xffffff8000687910


class Monitor:
    def __init__(self, guest):
        self.guest = guest
        self.buffer = b""
        if 'QMP' not in self.receive():
            raise ValueError("Missing QMP greeting")
        self.command('qmp_capabilities')

    def receive(self):
        deadline = time.monotonic() + 6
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


def main(args):
    work = Path(args[0]).parent
    serial = work / 'serial'
    trace = work / 'trace'
    def read(path):
        return path.read_bytes().decode(errors='replace').replace('\r', '') if path.exists() else ''

    samples = []
    duration = int(os.environ.get('PT_OBSERVE_SECONDS', '12'))
    if not 3 <= duration <= 600:
        raise SystemExit("PT_OBSERVE_SECONDS must be 3 through 600")
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as guest:
        try:
            monitor = Monitor(guest)
            deadline = time.monotonic() + 90
            started = None
            while time.monotonic() < deadline:
                log = read(serial)
                if guest.poll() is not None or 'echo %lasterror%' in log or 'panic(cpu' in log:
                    break
                if '[RTCLOCK]' in log and BANNER in log:
                    if started is None:
                        started = time.monotonic()
                        deadline = started + duration
                    values = [monitor.read(addr, size) for addr, size in
                              [(CSWTIME,'w'), (TICK,'w'), (CATALOGUE,'g'), (ROOTVNODE,'g')]]
                    if None not in values:
                        samples.append(tuple(values))
                        print('csw=%d tick=%d IOCatalogue=%#x rootvnode=%#x' % tuple(values), flush=True)
                time.sleep(1 if started else 0.25)
        finally:
            if guest.poll() is None:
                guest.terminate()
                try:
                    guest.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    guest.kill()
                    guest.wait()
            print(read(trace))
            log = read(serial)
            print(re.sub(r'\x1b\[[0-9;=]*[A-Za-z]', '', log))
    if 'panic(cpu' in log or 'echo %lasterror%' in log or guest.returncode not in (0, -15, -9):
        raise SystemExit("Boot failure or guest panic")
    if not samples or len(samples)<2 or not started or time.monotonic() < deadline:
        raise SystemExit("Incomplete observation or unsupported kernel build")
    csw, tick, catalogue, root = samples[-1]
    if not csw or tick <= samples[-2][1] or not catalogue:
        raise SystemExit("Scheduler or IOKit catalogue check failed")
    print('PASS: XNU scheduler advances and IOCatalogue exists.')
    print('Root vnode observed.' if root else 'No root vnode observed. Installer startup unconfirmed.')


if __name__ == '__main__':
    main(sys.argv[1:])
