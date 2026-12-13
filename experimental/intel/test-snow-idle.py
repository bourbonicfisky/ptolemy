"""Check opt-in MWAIT handling in the private x86 emulator."""
import argparse
from pathlib import Path
import subprocess
import tempfile

from vm_storage import vm_root


def run(qemu, data):
    with tempfile.TemporaryDirectory(dir=vm_root()) as tmp:
        disk = Path(tmp) / 'idle.img'
        source = Path(__file__).resolve().parent / 'optics/idle.asm'
        subprocess.run(['nasm', '-f', 'bin', source, '-o', disk], check=True)
        with disk.open('ab') as f:
            f.truncate(1024 * 1024)
        # Bit n means ECX=n generated #GP. Only ECX=1 changes, and only
        # with the option enabled on a dedicated TCG thread.
        for mode, option, faults in [('multi', '', 6), ('multi', ',pt-snow-idle=on', 4),
                                     ('single', ',pt-snow-idle=on', 6)]:
            result = subprocess.run([
                qemu, '-L', data, '-machine', 'q35', '-accel', 'tcg,thread=' + mode,
                '-cpu', 'core2duo' + option, '-smp', '2', '-m', '64', '-nodefaults',
                '-display', 'none', '-nic', 'none', '-no-reboot',
                '-device', 'isa-debug-exit,iobase=0xf4,iosize=4',
                '-drive', f'if=ide,format=raw,file={disk},snapshot=on'
            ], timeout=15)
            if result.returncode != (faults << 1 | 1):
                raise RuntimeError(f'MWAIT {mode}{option}: unexpected exit {result.returncode}')
            print(f'PASS: MWAIT {mode}{option} fault mask {faults:#x}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qemu', type=Path)
    parser.add_argument('--data', type=Path, default=Path('/Applications/UTM.app/Contents/Resources/qemu'))
    args = parser.parse_args()
    run(args.qemu.resolve(strict=True), args.data.resolve(strict=True))
