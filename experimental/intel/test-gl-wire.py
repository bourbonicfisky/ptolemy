"""Exercise the local triangle receiver with fragmented and invalid input."""
import socket
import struct
import subprocess
import sys


def read_frame(stream, packed):
    size = 480 * 360 * 4
    if not packed:
        return stream.read(size)
    length, = struct.unpack('<I', stream.read(4))
    assert 0 < length <= size and length % 8 == 0
    if length == size:
        return stream.read(size)
    data = bytearray()
    for count, color in struct.iter_unpack('<I4s', stream.read(length)):
        assert 0 < count <= (size - len(data)) // 4
        data.extend(color * count)
    assert len(data) == size
    return data


def check(exe, invalid=False, packed=False, compare=False):
    args = [exe, '--reference'] + (['--packed'] if packed else []) + ['--serve']
    if compare:
        args.insert(2, "--compare")
    with subprocess.Popen(args, stdout=subprocess.PIPE, text=True) as host:
        try:
            assert host.stdout.readline().startswith('PASS')
            port = int(host.stdout.readline().split()[1])
            for _ in range(4 if compare else 1):
                with socket.create_connection(('127.0.0.1', port), timeout=5) as client:
                    stream = client.makefile('rb')
                    with stream:
                        if invalid:
                            client.sendall(struct.pack('<f', float('nan')) + bytes(860))
                            assert stream.read(1) == b''
                        else:
                            for rgb in [(1, 0, 0), (0, 1, 0), None]:
                                colors = [rgb] * 3 if rgb else [(1,0,0), (0,1,0), (0,0,1)]
                                triangle = b''.join(struct.pack('<6f', x, y, 0, *color)
                                                    for (x, y), color in zip(
                                                        [(-.8, -.8), (.8, -.8), (0, .8)], colors))
                                batch = triangle + bytes(864 - len(triangle))
                                client.sendall(batch[:7])
                                client.sendall(batch[7:])
                                pixels = read_frame(stream, packed)
                                assert len(pixels) == 480 * 360 * 4
                                center = (180 * 480 + 240) * 4
                                sample = pixels[center:center+4]
                                if rgb:
                                    assert sample == bytes(c * 255 for c in (*rgb, 1))
                                else:
                                    assert all(abs(x-y) <= 1 for x, y in zip(sample, (64,64,128,255)))
                                assert pixels[:4] == bytes([9, 14, 31, 255])
            assert host.wait(timeout=4) == int(invalid)
            if compare:
                summaries = host.stdout.read()
                assert summaries.count('Rendered 3 guest batches') == 4
                assert summaries.count('Host mean ms') == 4
        finally:
            if host.poll() is None:
                host.kill()


if __name__ == '__main__':
    check(sys.argv[1])
    check(sys.argv[1], packed=True)
    check(sys.argv[1], packed=True, compare=True)
    check(sys.argv[1], invalid=True)
    print('PASS: raw and compressed host frames and rejection of nonfinite vertices')
