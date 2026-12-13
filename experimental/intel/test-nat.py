"""Boot QEMU's iPXE ROM and exercise TCP through the production NAT backend."""
import os
from pathlib import Path
import secrets
import socket
import subprocess
from unittest.mock import patch

from network import network_args
from vm_storage import require_nonboot


def main():
    exe = Path(os.environ['QEMU'])
    work = require_nonboot(exe.parent)
    with socket.socket() as server:
        server.bind(('127.0.0.1', 0))
        server.listen(2)
        server.settimeout(30)
        url = f'http://10.0.2.2:{server.getsockname()[1]}'
        first, second = (secrets.token_hex(12) for _ in range(2))
        with patch.dict(os.environ, PT_NETWORK='nat', PT_NET_TEST='0', PT_OFFLINE_NIC='0'):
            devices = network_args()
        devices[devices.index('-netdev') + 1] += f',bootfile={url}/{first}'
        # The normal guest suppresses PCI option ROMs. Load iPXE separately
        # so the NIC and SLIRP configuration stay identical to boot-snow.
        args = [exe, '-L', os.environ['QEMU_DATA'], '-machine', 'q35,accel=tcg',
                '-display', 'none', '-nic', 'none', *devices, '-option-rom',
                'pxe-e1000.rom', '-boot', 'n', '-no-reboot']
        with subprocess.Popen(args, cwd=work) as guest:
            try:
                for token, command in [(first, f'chain {url}/{second}'), (second, 'exit')]:
                    client, _ = server.accept()
                    with client:
                        client.settimeout(4)
                        with client.makefile('rb') as stream:
                            line = stream.readline(512)
                            if not line.startswith(f'GET /{token} HTTP/1.'.encode()):
                                raise ValueError('Unexpected iPXE request')
                            for _ in range(32):
                                if stream.readline(1024) == b'\r\n':
                                    break
                            else:
                                raise ValueError('Invalid HTTP headers')
                        body = f'#!ipxe\n{command}\n'.encode()
                        client.sendall(f'HTTP/1.0 200 OK\r\nContent-Length: {len(body)}\r\n\r\n'.encode() + body)
                print('PASS: iPXE fetched a script and followed a fresh HTTP challenge through NAT')
            finally:
                if guest.poll() is None:
                    guest.terminate()
                    try:
                        guest.wait(timeout=4)
                    except subprocess.TimeoutExpired:
                        guest.kill()


if __name__ == '__main__':
    main()
