"""Boot a trusted test program on a private QEMU build with the Optics PCI device."""
import argparse
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import time

from vm_storage import vm_root

here = Path(__file__).resolve().parent
Monitor = runpy.run_path(str(here / 'kernel-probe.py'))['Monitor']


def expected():
    pixels = bytearray(640 * 480 * 3)
    for y in range(3, 7):
        pixels[(y*640+2)*3:(y*640+7)*3] = bytes.fromhex('1a334d') * 5
    # Geometric reference, independent of the command processor and shaders.
    for left, width, height, color in [(16, 32, 31, 'ff0000'), (20, 16, 15, 'bf0040')]:
        for y in range(height):
            for x in range(width):
                if (x + .5)/width + (y + .5)/height < 1:
                    offset = 3*((y+left)*640 + x+left)
                    pixels[offset:offset+3] = bytes.fromhex(color)
    return b'P6\n640 480\n255\n' + pixels


def run(work, exe, data, metal=False):
    disk = work / 'pci.img'
    subprocess.run(['nasm', '-f', 'bin', '-I', str(here/'optics') + '/',
                    here/'optics/pci.asm', '-o', disk], check=True)
    with disk.open('ab') as f:
        f.truncate(1024 * 1024)
    report = work / 'status'
    report.touch()
    env = dict(os.environ, OPTICS_INTERNAL='1', OPTICS_STRICT='1', OPTICS_2D_CONTRACT='1', TMPDIR=str(work))
    env.pop('PT_RADEON_ID', None)
    args = [exe, '-L', data, '-machine', 'q35,accel=tcg', '-cpu', 'core2duo',
            '-m', '64', '-nodefaults', '-display', 'none', '-nic', 'none',
            '-device', "pt-optics,addr=05.0,metal=" + ("on" if metal else "off"), '-debugcon', 'file:status',
            '-drive', 'if=ide,format=raw,file=pci.img,snapshot=on', '-qmp', 'stdio']
    log = work / 'device.log'
    with log.open('wb') as stderr, subprocess.Popen(
            args, cwd=work, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr) as vm:
        try:
            monitor = Monitor(vm)
            for boot in (1, 2):
                if boot == 2:
                    monitor.command('system_reset')
                deadline = time.monotonic() + 15
                while len(report.read_bytes()) < boot:
                    if vm.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError(f'No PCI result on boot {boot}')
                    time.sleep(.04)
                status = report.read_bytes()
                if status != b'K' * boot:
                    raise RuntimeError(f'PCI guest failed on boot {boot}: {status!r} (see pci.asm)')
                cards = [d for bus in monitor.command('query-pci') for d in bus['devices']
                         if d['id']['vendor'] == 0x1002 and d['id']['device'] == 0x4e44]
                if len(cards) != 1:
                    raise RuntimeError(f'Expected one Optics card, got {cards}')
                bars = {r['bar']: r['size'] for r in cards[0]['regions'] if r['address'] > 0}
                if bars != {0: 128 << 20, 2: 65536}:
                    raise RuntimeError(f'Incorrect PCI mapping: {bars}')
                dump = work / f'boot-{boot}.ppm'
                monitor.command('screendump', filename=str(dump))
                if dump.read_bytes() != expected():
                    raise RuntimeError(f'QEMU scanout mismatch on boot {boot}')
                print(f'PASS: PCI boot {boot}, BAR0/2, INTx handler, DMA gating, fence, 307200 RGB pixels')
            monitor.command('quit')
            if vm.wait(timeout=5):
                raise RuntimeError('QEMU shutdown failed')
        except Exception:
            diagnostic = log.read_text(errors='replace')
            if metal and 'Optics requires a visible Metal device' in diagnostic:
                print('Optics PCI device could not access Metal')
                raise SystemExit(77)
            print(diagnostic[-2048:])
            raise
        finally:
            if vm.poll() is None:
                vm.kill()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qemu', type=Path)
    parser.add_argument('--data', type=Path, default=Path('/Applications/UTM.app/Contents/Resources/qemu'))
    parser.add_argument('--metal', action='store_true', help='require the production Optics renderer')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=vm_root()) as temp:
        run(Path(temp), args.qemu.resolve(strict=True), args.data.resolve(strict=True), args.metal)
