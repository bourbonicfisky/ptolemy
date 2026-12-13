"""Drive the actual Optics command processor from a disposable x86 BIOS probe."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from vm_storage import vm_root

src = Path(__file__).resolve().parent / 'optics'


def run(work, host):
    disk = work / 'probe.img'
    subprocess.run(['nasm', '-f', 'bin', '-I', str(src) + '/', src / 'probe.asm', '-o', disk], check=True)
    with disk.open('ab') as f:
        f.truncate(1024 * 1024)
    with (work / 'guest.ram').open('xb') as f:
        f.truncate(64 << 20)
    env = dict(os.environ, OPTICS_INTERNAL='1', OPTICS_STRICT='1', OPTICS_2D_CONTRACT='1')
    env.pop('PT_RADEON_ID', None)
    args = [os.environ['QEMU'], '-L', os.environ['QEMU_DATA'],
            '-machine', 'q35,accel=tcg,memory-backend=ram', '-m', '64', '-cpu', 'core2duo',
            '-object', 'memory-backend-file,id=ram,size=64M,share=on,mem-path=guest.ram',
            '-nodefaults', '-display', 'none', '-nic', 'none', '-no-reboot',
            '-drive', 'if=ide,format=raw,file=probe.img,snapshot=on',
            '-device', 'isa-debug-exit,iobase=0xf4,iosize=1']
    with subprocess.Popen([host], cwd=work, env=env) as card:
        try:
            guest = subprocess.run(args, cwd=work, timeout=18)
            if guest.returncode != 33:
                raise SystemExit(f'Optics guest failed, exit {guest.returncode}')
            if card.wait(timeout=3):
                raise SystemExit('Optics scanout or command accounting failed')
        finally:
            if card.poll() is None:
                card.kill()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--metal', action='store_true')
    mode = 'metal' if parser.parse_args().metal else 'reference'
    with tempfile.TemporaryDirectory(dir=vm_root()) as tmp:
        work = Path(tmp)
        host = work / 'optics-host'
        subprocess.run(['sh', src / 'build.sh', host, mode], check=True, env=dict(os.environ, TMPDIR=tmp))
        if mode == 'metal':
            status = subprocess.run([host, '--check-metal']).returncode
            if status:
                raise SystemExit(status)
        run(work, host)
        print(f'PASS: x86 to Optics ({mode}), GART, 2D fill, blended triangles, fence and 307200 scanout pixels')
