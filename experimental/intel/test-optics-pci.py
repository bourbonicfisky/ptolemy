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


def expected(primary=False, x1600=False, padded=False):
    pixels = bytearray(640 * 480 * 3)
    for y in range(3, 7):
        pixels[(y*640+2)*3:(y*640+7)*3] = bytes.fromhex('1a334d') * 5
    # Geometric reference, independent of the command processor and shaders.
    triangles = [(16, 16, 32, 31, 'ff0000'), (20, 20, 16, 15, 'bf0040')]
    if x1600:
        # The sprite samples columns 1 and 2. Row 1 is black.
        for y in (4, 5):
            start = (640*y + 36)*3
            pixels[start:start+24] = bytes.fromhex('123456'*4 + 'abcdef'*4)
        triangles.extend([(50, 50, 12, 11, '123456'), (4, 50, 12, 11, 'ffff00'),
                          (25, 50, 12, 11, 'abcdef')])
    for left, top, width, height, color in triangles:
        for y in range(height):
            for x in range(width):
                if (x + .5)/width + (y + .5)/height < 1:
                    offset = 3*((y+top)*640 + x+left)
                    pixels[offset:offset+3] = bytes.fromhex('abcdef' if left == 50 and x >= 6 else color)
    if primary:
        # The new surface has a half-green cursor over blue at the origin.
        width, height = (800, 600) if padded else (1024, 768)
        pixels = bytearray(3 * width * height)
        pixels[:3] = bytes.fromhex('00807f')
        pixels[-3:] = bytes.fromhex('192aff')
        return f'P6\n{width} {height}\n255\n'.encode() + pixels
    return b'P6\n640 480\n255\n' + pixels


def run(work, exe, data, metal=False, x1600=False, primary=False, deny=None, mode="desktop"):
    x1600 = x1600 or primary
    device = 'pt-optics-x1600-trace' if x1600 else 'pt-optics'
    device_id = 0x71c5 if x1600 else 0x4e44
    disk = work / 'pci.img'
    defines = ['-DX1600'] if x1600 else []
    if x1600 and metal and os.environ.get('PT_SNOW_POSTED') == '1':
        defines.append('-DPOSTED_DENY' if deny else '-DPOSTED')
    if deny:
        defines.append('-DDENY_' + deny.upper())
    if primary:
        defines.append('-DRV_BOOT')
        if mode != 'desktop':
            defines.append('-D' + mode.upper())
    subprocess.run(['nasm', *defines, '-f', 'bin', '-I', str(here/'optics') + '/',
                    here/'optics/pci.asm', '-o', disk], check=True)
    with disk.open('ab') as f:
        f.truncate(1024 * 1024)
    report = work / 'status'
    report.touch()
    env = dict(os.environ, OPTICS_INTERNAL='1', OPTICS_STRICT='1', OPTICS_2D_CONTRACT='1', TMPDIR=str(work))
    env.pop('PT_RADEON_ID', None)
    args = [exe, '-L', data, '-machine', 'q35,accel=tcg', '-cpu', 'core2duo',
            '-m', '64', '-nodefaults', '-display', 'none', '-nic', 'none',
            '-device', device + ",addr=05.0,metal=" + ("on" if metal else "off"), '-debugcon', 'file:status',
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
                if deny:
                    address = '40000000' if deny == 'ring' else '40001000'
                    # Device statistics accumulate across system resets.
                    fault = f'faults={boot} last={address}'
                    reports = [line for line in log.read_text().splitlines() if line.startswith('pt-ring ')]
                    if (status != b'F' * boot or len(reports) != boot or fault not in reports[-1]
                            or ' writes=0 ' not in reports[-1]):
                        raise RuntimeError(f'Expected blocked {deny} DMA at {address}, got {status!r}')
                    print(f'PASS: PCI boot {boot}, rejected {deny} DMA at {address}')
                    continue
                if status != b'K' * boot:
                    raise RuntimeError(f'PCI guest failed on boot {boot}: {status!r} (see pci.asm)')
                cards = [d for bus in monitor.command('query-pci') for d in bus['devices']
                         if d['id']['vendor'] == 0x1002 and d['id']['device'] == device_id]
                if len(cards) != 1:
                    raise RuntimeError(f'Expected one Optics card, got {cards}')
                bars = {r['bar']: r['size'] for r in cards[0]['regions'] if r['address'] > 0}
                if bars != {0: 128 << 20, 2: 65536}:
                    raise RuntimeError(f'Incorrect PCI mapping: {bars}')
                dump = work / f'boot-{boot}.ppm'
                monitor.command('screendump', filename=str(dump))
                if dump.read_bytes() != expected(primary, x1600, mode == 'padded'):
                    raise RuntimeError(f'QEMU scanout mismatch on boot {boot}')
                total = 480000 if mode == 'padded' else 786432 if primary else 307200
                print(f'PASS: PCI boot {boot}, {device}, BAR0/2, INTx handler, DMA gating, fence, {total} RGB pixels')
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
    parser.add_argument('--check-permissions', action='store_true', help='exercise invalid PCIe mappings and permissions')
    parser.add_argument('--primary', action='store_true', help='also test RV530 1024x768 linear scanout')
    parser.add_argument('--x1600', action='store_true', help='test PCIe, indexed RV530 identification and R500 rendering')
    parser.add_argument('--metal', action='store_true', help='require the production Optics renderer')
    args = parser.parse_args()
    if args.check_permissions and args.primary:
        parser.error('the primary mode exercises disabled permission checks')
    for deny in (('ring', 'fence', 'empty', 'address') if args.check_permissions else (None,)):
        for mode in (('desktop', 'fullscreen', 'padded') if args.primary else ('desktop',)):
            if mode == 'padded':
                print('Testing Snow Leopard 800x600 with 832-pixel row pitch')
            elif mode == 'fullscreen':
                print('Testing Snow Leopard full-screen GL layout 0x00300002')
            with tempfile.TemporaryDirectory(dir=vm_root()) as temp:
                run(Path(temp), args.qemu.resolve(strict=True), args.data.resolve(strict=True),
                    args.metal, args.x1600 or args.check_permissions, args.primary, deny, mode)
