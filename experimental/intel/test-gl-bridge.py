"""Build and run the fixed-function cube bridge on an Apple silicon host."""
import argparse
import os
from pathlib import Path
import socket
import subprocess
import tempfile

from vm_storage import vm_root


def deliver(work, port):
    guest = work / 'cube'
    subprocess.run(['clang', '-arch', 'x86_64', '-mmacosx-version-min=10.6',
                    '-nostdlib', '-Wl,-e,_start', '-Wl,-no_pie', '-Wall', '-O2',
                    '-lSystem', '-framework', 'Cocoa', '-framework', 'OpenGL',
                    '-lobjc', f'-DPT_GL_HOST={port}', 'guest-window.m', 'guest-start.s',
                    '-o', guest], check=True)
    with socket.socket() as sender:
        sender.bind(('127.0.0.1', 0))
        sender.listen(1)
        sender.settimeout(210)
        print('Run in the disposable installer Terminal within three minutes', flush=True)
        print(f'cd /var/tmp && cat < /dev/tcp/10.0.2.2/{sender.getsockname()[1]} > pt-cube'
              ' && chmod +x pt-cube && ./pt-cube', flush=True)
        client, _ = sender.accept()
        with client:
            client.settimeout(8)
            client.sendall(guest.read_bytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--reference', action='store_true', help='Use CPU rasterization instead of Metal')
    parser.add_argument('--guest', action='store_true', help='Serve the cube to a running NAT guest')
    options = parser.parse_args()
    os.chdir(Path(__file__).resolve().parent)
    with tempfile.TemporaryDirectory(dir=vm_root()) as folder:
        work = Path(folder)
        os.environ['TMPDIR'] = folder + '/'
        exe = work / 'gl-host'
        subprocess.run(['clang', '-Wall', '-Werror', '-O2', '-fobjc-arc', '-framework',
                        'Metal', '-framework', 'Foundation', 'gl-host.m', '-o', exe], check=True)
        args = [exe] + (['--reference'] if options.reference else [])
        if not options.guest:
            return subprocess.run(args, timeout=30).returncode
        with subprocess.Popen(args + ['--serve'], stdout=subprocess.PIPE, text=True) as host:
            try:
                for line in host.stdout:
                    if line.startswith('PORT '):
                        deliver(work, int(line.split()[1]))
                    else:
                        print(line, end='', flush=True)
                return host.wait()
            finally:
                if host.poll() is None:
                    host.kill()


if __name__ == '__main__':
    raise SystemExit(main())
