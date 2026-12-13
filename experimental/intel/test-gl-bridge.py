"""Build and run the fixed-function cube bridge on an Apple silicon host."""
import argparse
import os
from pathlib import Path
import socket
import subprocess
import tempfile

from vm_storage import vm_root


def deliver(work, port, library, compare, verify):
    guest = work / 'cube'
    subprocess.run(['clang', '-arch', 'x86_64', '-mmacosx-version-min=10.6',
                    '-nostdlib', '-Wl,-e,_start', '-Wl,-no_pie', '-Wall', '-O2',
                    '-lSystem', '-framework', 'Cocoa', '-framework', 'OpenGL',
                    '-lobjc', *([] if library else [f'-DPT_GL_HOST={port}']), 'guest-window.m', 'guest-start.s',
                    '-o', guest], check=True)
    files = [guest]
    if library:
        dylib = work / 'pt.dylib'
        subprocess.run(['clang', '-arch', 'x86_64', '-mmacosx-version-min=10.6', '-dynamiclib',
                        '-O2', '-Wall', '-Werror', '-framework', 'OpenGL', f'-DPT_GL_PORT={port}',
                        'gl-library.c', '-o', dylib], check=True)
        files.append(dylib)
    with socket.socket() as sender:
        sender.bind(('127.0.0.1', 0))
        sender.listen(2)
        sender.settimeout(210)
        print('Run in the disposable installer Terminal within three minutes', flush=True)
        source = f"/dev/tcp/10.0.2.2/{sender.getsockname()[1]}"
        command = f"cd /var/tmp && cat < {source} > pt-cube && chmod +x pt-cube && "
        if library:
            command += f"cat < {source} > pt.dylib && DYLD_INSERT_LIBRARIES=./pt.dylib "
        if verify:
            command += "PT_GL_VERIFY=1 "
        if compare:
            # Each process gets the same library and GL workload. Reverse
            # the order in the second pair to reduce warm-up bias.
            setup, _, launch = command.rpartition(' && ')
            print(setup + ' && for f in 1 0 0 1; do PT_GL_FULL=$f ' +
                  launch + './pt-cube; done', flush=True)
        else:
            print(command + "./pt-cube", flush=True)
        for file in files:
            client, _ = sender.accept()
            with client:
                client.settimeout(8)
                client.sendall(file.read_bytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--reference', action='store_true', help='Use CPU rasterization instead of Metal')
    parser.add_argument('--guest', action='store_true', help='Serve the cube to a running NAT guest')
    parser.add_argument('--library', action='store_true', help='Use a separate GL library and compressed frames')
    parser.add_argument('--compare', action='store_true', help='Compare full and bounded pixel draws in four runs')
    parser.add_argument('--verify', action='store_true', help='Compare the first guest back buffer to the host pixels')
    options = parser.parse_args()
    if options.verify and not options.library:
        parser.error('--verify requires --library')
    if options.compare and not options.library:
        parser.error('--compare requires --library')
    if options.library and not options.guest:
        parser.error('--library requires --guest')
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
        if options.compare:
            args.append('--compare')
        if options.library:
            args.append('--packed')
        with subprocess.Popen(args + ['--serve'], stdout=subprocess.PIPE, text=True) as host:
            try:
                for line in host.stdout:
                    if line.startswith('PORT '):
                        deliver(work, int(line.split()[1]), options.library, options.compare, options.verify)
                    else:
                        print(line, end='', flush=True)
                return host.wait()
            finally:
                if host.poll() is None:
                    host.kill()


if __name__ == '__main__':
    raise SystemExit(main())
