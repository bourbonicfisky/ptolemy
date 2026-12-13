"""Exercise the local triangle receiver with fragmented and invalid input."""
import socket
import struct
import subprocess
import sys


def check(exe, invalid=False):
    with subprocess.Popen([exe, '--reference', '--serve'], stdout=subprocess.PIPE, text=True) as host:
        try:
            assert host.stdout.readline().startswith('PASS')
            port = int(host.stdout.readline().split()[1])
            with socket.create_connection(('127.0.0.1', port), timeout=5) as client:
                stream = client.makefile('rb')
                with stream:
                    if invalid:
                        client.sendall(struct.pack('<f', float('nan')) + bytes(860))
                        assert stream.read(1) == b''
                    else:
                        for rgb in [(1, 0, 0), (0, 1, 0)]:
                            triangle = b''.join(struct.pack('<6f', x, y, 0, *rgb)
                                                for x, y in [(-.8, -.8), (.8, -.8), (0, .8)])
                            batch = triangle + bytes(864 - len(triangle))
                            client.sendall(batch[:7])
                            client.sendall(batch[7:])
                            pixels = stream.read(480 * 360 * 4)
                            assert len(pixels) == 480 * 360 * 4
                            center = (180 * 480 + 240) * 4
                            assert pixels[center:center+4] == bytes(c * 255 for c in (*rgb, 1))
                            assert pixels[:4] == bytes([9, 14, 31, 255])
            assert host.wait(timeout=4) == int(invalid)
        finally:
            if host.poll() is None:
                host.kill()


if __name__ == '__main__':
    check(sys.argv[1])
    check(sys.argv[1], invalid=True)
    print('PASS: two host-rendered frames and rejection of nonfinite vertices')
