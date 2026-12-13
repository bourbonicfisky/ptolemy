"""Exercise the preview commands and disconnected PCI device in a diskless guest."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import time
from unittest.mock import patch

from network import network_args

from vm_storage import require_nonboot

probe = runpy.run_path(str(Path(__file__).with_name('kernel-probe.py')))


def check_networks(work, data):
    # Hold CPUs in reset throughout, even when checking unrestricted NAT.
    for mode, expected in [('none', ''), ('offline', 'offline-nic:'),
                           ('isolated', 'restrict=on'), ('nat', 'restrict=off')]:
        with patch.dict(os.environ, PT_NETWORK=mode, PT_NET_TEST='0', PT_OFFLINE_NIC='0'):
            args = [os.environ['QEMU'], '-L', str(data), '-machine', 'q35,accel=tcg',
                    '-display', 'none', '-nic', 'none', '-S', '-qmp', 'stdio', *network_args()]
        with subprocess.Popen(args, cwd=work, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as guest:
            try:
                monitor = probe['Monitor'](guest)
                if monitor.command('query-status')['running']:
                    raise RuntimeError('Expected paused guest')
                info = monitor.command('human-monitor-command', **{'command-line': 'info network'})
                if ((mode == 'none' and info.strip()) or expected not in info
                        or ('type=user' in info) != (mode in ('isolated', 'nat'))):
                    raise RuntimeError(f'Unexpected {mode} configuration {info}')
                monitor.command('quit')
                if guest.wait(timeout=5):
                    raise RuntimeError('QEMU shutdown failed')
            finally:
                if guest.poll() is None:
                    guest.kill()
    print('PASS: paused QEMU network configurations')


def check_svga(work, data):
    """Read the virtual adapter's SVGA_REG_CAPABILITIES in a diskless VM."""
    args = [os.environ['QEMU'], '-L', str(data), '-machine', 'q35,accel=tcg',
            '-display', 'none', '-nic', 'none', '-vga', 'none',
            '-device', 'vmware-svga,id=svga', '-qmp', 'stdio']
    with subprocess.Popen(args, cwd=work, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as guest:
        try:
            monitor = probe['Monitor'](guest)
            deadline = time.monotonic() + 10
            while True:
                buses = monitor.command('query-pci')
                card = next(d for bus in buses for d in bus['devices'] if d['qdev_id'] == 'svga')
                port = next(r['address'] for r in card['regions'] if r['bar'] == 0 and r['type'] == 'io')
                if 0 < port < 65535:
                    break
                if time.monotonic() > deadline:
                    raise RuntimeError('Firmware did not assign SVGA I/O ports')
                time.sleep(0.1)
            monitor.command('stop')

            def hmp(command):
                return monitor.command('human-monitor-command', **{'command-line': command})

            if hmp(f'o /w {port} 17').strip():
                raise RuntimeError('Could not select SVGA capabilities register')
            reply = hmp(f'i /w {port+1}')
            if not reply.startswith('portl['):
                raise RuntimeError(reply)
            caps = int(reply.split('=')[1], 16)
            if caps in (0, 0xffffffff):
                raise RuntimeError('No valid SVGA capabilities')
            print(f'VMware SVGA capabilities {caps:#010x}, SVGA_CAP_3D={bool(caps & 0x4000)}')
            monitor.command('quit')
            if guest.wait(timeout=5):
                raise RuntimeError('QEMU shutdown failed')
        finally:
            if guest.poll() is None:
                guest.kill()


def main():
    work = require_nonboot(Path(os.environ['QEMU']).parent)
    data = Path(os.environ['QEMU_DATA'])
    check_networks(work, data)
    check_svga(work, data)
    shutil.copyfile(data / 'edk2-i386-vars.fd', work / 'vars.fd')
    args = [os.environ['QEMU'], '-L', os.environ['QEMU_DATA'],
            '-machine', 'q35,accel=tcg', '-cpu', 'core2duo', '-smp', '2',
            '-m', '512',
            '-drive', f'if=pflash,format=raw,readonly=on,file={data}/edk2-x86_64-code.fd',
            '-drive', 'if=pflash,format=qcow2,file=vars.fd', '-nic', 'none', '-display', 'none',
            '-device', 'pci-ohci,id=usb', '-device', 'usb-kbd,bus=usb.0',
            '-device', 'usb-tablet,bus=usb.0',
            '-device', 'e1000-82545em,id=offline-nic,romfile=', '-qmp', 'stdio']
    with subprocess.Popen(args, cwd=work, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as guest:
        try:
            monitor = probe['Monitor'](guest)
            buses = monitor.command('query-pci')
            cards = [d['id'] for bus in buses for d in bus['devices']
                     if d['qdev_id'] == 'offline-nic']
            if len(cards) != 1 or (cards[0]['vendor'], cards[0]['device']) != (0x8086, 0x100f):
                raise RuntimeError(f'Unexpected Intel adapter {cards}')
            # Wait for guest firmware to initialize the tablet.
            deadline = time.monotonic() + 10
            while not probe['select_tablet'](monitor):
                if time.monotonic() >= deadline:
                    raise RuntimeError(monitor.command('query-mice'))
                time.sleep(0.1)
            for action in (b'rightdown', b'move', b'rightup', b'wheelup', b'wheeldown'):
                probe['send_input'](monitor, action + b' 16384 16384')
            for key in (b'home', b'end', b'pgup', b'pgdn'):
                probe['send_input'](monitor, b'key ' + key)
            monitor.command('quit')
            if guest.wait(timeout=5):
                raise RuntimeError('QEMU shutdown failed')
            print('PASS: PCI 8086:100f, active USB tablet and QMP input commands')
        finally:
            if guest.poll() is None:
                guest.kill()


if __name__ == '__main__':
    main()
