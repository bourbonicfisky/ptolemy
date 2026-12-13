"""Deliver a CFNetwork probe and serve one public HTTPS fetch via guest-web."""
import argparse
import hashlib
from http.server import HTTPServer
import os
from pathlib import Path
import socket
import subprocess
import tempfile

from guest_web import Web
from vm_storage import vm_root

here = Path(__file__).resolve().parent


class Probe(Web):
    def do_GET(self):
        if self.path != 'http://chatgpt.com/robots.txt':
            return self.send_error(403)
        super().do_GET()

    def extra_headers(self, body):
        self.server.digest = hashlib.sha256(body).hexdigest()
        self.send_header("X-Ptolemy-SHA256", self.server.digest)


def build(tmp, port):
    exe = Path(tmp) / 'http'
    subprocess.run(['clang', '-arch', 'x86_64', '-mmacosx-version-min=10.6', '-nostdlib',
                    '-Wl,-headerpad_max_install_names', '-Wl,-e,_start', '-Wl,-no_pie',
                    '-Wall', '-Werror', '-O2', '-lSystem',
                    '-framework', 'CoreFoundation', '-framework', 'CFNetwork',
                    f'-DPT_PROXY_PORT={port}', 'guest-http.c', 'guest-start.s',
                    '-o', exe], cwd=here, check=True, env=dict(os.environ, TMPDIR=tmp))
    # On 10.6 CFNetwork lives inside the CoreServices umbrella.
    base = '/System/Library/Frameworks/'
    lib = 'CFNetwork.framework/Versions/A/CFNetwork'
    subprocess.run(['install_name_tool', '-change', base + lib,
                    base + 'CoreServices.framework/Versions/A/Frameworks/' + lib, exe], check=True)
    return exe


def deliver(exe):
    with socket.socket() as sender:
        sender.bind(('127.0.0.1', 0))
        sender.listen(1)
        sender.settimeout(180)
        print('In installer Terminal within three minutes', flush=True)
        print(f'cd /var/tmp && cat < /dev/tcp/10.0.2.2/{sender.getsockname()[1]} > pt-http '
              '&& chmod +x pt-http && ./pt-http', flush=True)
        client, _ = sender.accept()
        with client:
            client.settimeout(10)
            client.sendall(exe.read_bytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--native', action='store_true',
                        help='test guest DNS and HTTPS without the Ptolemy proxy')
    args = parser.parse_args()
    if args.native:
        with tempfile.TemporaryDirectory(dir=vm_root()) as tmp:
            deliver(build(tmp, 0))
        return
    with HTTPServer(('127.0.0.1', 0), Probe) as proxy, tempfile.TemporaryDirectory(dir=vm_root()) as tmp:
        proxy.hosts = {'chatgpt.com'}
        proxy.timeout = 45
        proxy.digest = None
        exe = build(tmp, proxy.server_port)
        deliver(exe)
        proxy.handle_request()
        if not proxy.digest:
            raise SystemExit('No successful guest HTTP request')
        print('Host SHA-256 (check for PASS in the guest)', proxy.digest, sep='\n')


if __name__ == '__main__':
    main()
