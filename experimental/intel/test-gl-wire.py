"""Exercise the local triangle receiver with fragmented and invalid input."""
import os
from pathlib import Path
import tempfile
import re
import socket
import struct
import subprocess
import sys


# Exercise the same guest protocol on the reference and real GPU backends.
backend = [] if sys.argv[2:] == ['--metal'] else ['--reference']


def read_frame(stream, packed):
    size = 480 * 360 * 4
    if not packed:
        return stream.read(size)
    length, = struct.unpack('<I', stream.read(4))
    assert 0 < length <= size and length % 4 == 0
    if length == size:
        return stream.read(size)
    data = bytearray()
    packet = stream.read(length)
    i = 0
    while i < length:
        tag, = struct.unpack_from('<I', packet, i)
        i += 4
        count = tag & 0x7fffffff
        assert 0 < count <= (size - len(data)) // 4
        literal = tag >> 31
        stored = 4 * count if literal else 4
        assert i + stored <= length
        data.extend(packet[i:i+stored] * (1 if literal else count))
        i += stored
    assert len(data) == size
    return data


def check(exe, invalid=False, packed=False, compare=None):
    args = [exe, *backend] + (['--packed'] if packed else []) + ['--serve']
    if compare:
        args.insert(1 + len(backend), compare)
    with subprocess.Popen(args, stdout=subprocess.PIPE, text=True) as host:
        try:
            assert host.stdout.readline().startswith('PASS')
            port = int(host.stdout.readline().split()[1])
            baseline = {}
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
                                if compare:
                                    assert baseline.setdefault(rgb, pixels) == pixels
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
                if compare == '--compare-runs':
                    sizes = list(map(int, re.findall(r'(\d+) response bytes', summaries)))
                    assert len(sizes) == 4 and sizes[0] == sizes[3] > sizes[1] == sizes[2]
        finally:
            if host.poll() is None:
                host.kill()


def check_display(exe):
    with tempfile.TemporaryDirectory() as root, tempfile.TemporaryFile() as overlay:
        capture = Path(root) / 'capture'
        env = dict(os.environ, PT_DISPLAY_CAPTURE=str(capture), PT_OVERLAY_FD=str(overlay.fileno()))
        with subprocess.Popen([exe, *backend, '--offscreen', '--serve'],
                              stdout=subprocess.PIPE, text=True, env=env, pass_fds=(overlay.fileno(),)) as host:
            try:
                assert host.stdout.readline().startswith('PASS')
                port = int(host.stdout.readline().split()[1])
                with socket.create_connection(('127.0.0.1', port), timeout=5) as sock:
                    for seq in (1, 2, 3):
                        # Upper triangle in GL coordinates maps to the top image rows.
                        data = b''.join(struct.pack('<6f', x, y, 0, seq/3, 0, 0)
                                        for x, y in [(-.8, .1), (.8, .1), (0, .9)])
                        origin = struct.pack('<ii', -seq, seq * 11)
                        sock.sendall(data.ljust(864, bytes(1)) + origin)
                        assert sock.recv(4, socket.MSG_WAITALL) == struct.pack('<I', 0x80000000 | seq)
                        # The shared slot must already contain this frame before the ack.
                        assert os.pread(overlay.fileno(), 8, 0) == origin
                        assert os.pread(overlay.fileno(), 4, 8+(90*480+240)*4) == bytes([seq*85, 0, 0, 255])
                assert host.wait(timeout=4) == 0
                assert 'Rendered 3 guest batches, 12 response bytes' in host.stdout.read()
                frames = capture.read_bytes()
                assert len(frames) == 3 * 480 * 360 * 4
                assert overlay.read() == origin + frames[-480*360*4:]
                for index in range(3):
                    top = (index * 360 * 480 + 90 * 480 + 240) * 4
                    bottom = top + 180 * 480 * 4
                    assert frames[top:top+4] == bytes([(index+1)*85, 0, 0, 255])
                    assert frames[bottom:bottom+4] == bytes([9, 14, 31, 255])
            finally:
                if host.poll() is None:
                    host.kill()


if __name__ == '__main__':
    if len(sys.argv) != 2 and sys.argv[2:] != ['--metal']:
        raise SystemExit('usage: test-gl-wire.py HOST [--metal]')
    check_display(sys.argv[1])
    check(sys.argv[1])
    check(sys.argv[1], packed=True)
    check(sys.argv[1], packed=True, compare="--compare")
    check(sys.argv[1], packed=True, compare="--compare-runs")
    check(sys.argv[1], invalid=True)
    print('PASS: raw, run and mixed host frames and rejection of nonfinite vertices')
