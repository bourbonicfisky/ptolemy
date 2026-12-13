"""Exercise the preview commands and disconnected PCI device in a diskless guest."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import time

from vm_storage import require_nonboot

probe = runpy.run_path(str(Path(__file__).with_name('kernel-probe.py')))


def main():
    work = require_nonboot(Path(os.environ['QEMU']).parent)
    data = Path(os.environ['QEMU_DATA'])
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
