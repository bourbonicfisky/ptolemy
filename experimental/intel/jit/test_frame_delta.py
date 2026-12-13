"""Check each bit in the host and guest frame codecs with arbitrary data."""
from io import BytesIO
from pathlib import Path
import random
import struct
import subprocess

import frame_delta
from handoff import HERE, STACK_FRAME, guest_args, read_exact


def changed(before, after, refresh):
    # Independent reference for byte order and the mapping of bits to words.
    old = struct.unpack('<50Q', before)
    new = struct.unpack('<50Q', after)
    indices = [i for i in range(50) if refresh or old[i] != new[i]]
    return struct.pack('<Q', sum(2**i for i in indices)) + b''.join(
        struct.pack('<Q', new[i]) for i in indices)


def cases():
    rng = random.Random(106)
    frame = rng.randbytes(STACK_FRAME)
    yield b'N' + frame, frame
    yield b'D' + bytes(8), frame
    for i in range(50):
        buf = bytearray(frame)
        buf[8*i:8*i+8] = rng.randbytes(8)
        yield b'D' + frame_delta.encode(frame, buf), bytes(buf)
        frame = bytes(buf)
    for i in range(96):
        buf = bytearray(frame)
        if i % 12 == 0:
            buf[:144] = rng.randbytes(144)
            request = b'R' + buf[:144]
        elif i % 12 == 1:
            buf[:] = rng.randbytes(STACK_FRAME)
            request = b'N' + buf
        else:
            for j in rng.sample(range(50), rng.randrange(51)):
                buf[j*8:j*8+8] = rng.randbytes(8)
            request = b'D' + frame_delta.encode(frame, buf)
        yield request, bytes(buf)
        frame = bytes(buf)


def main():
    bad = [(bytes(7), False), (bytes(8), True),
           (struct.pack('<Q', 1 << 50), False), (struct.pack('<Q', 1 << 63), False),
           (struct.pack('<Q', 1) + bytes(7), False),
           (struct.pack('<Q', frame_delta.ALL) + bytes(STACK_FRAME-1), True)]
    for data, refresh in bad:
        try:
            frame_delta.receive(BytesIO(data).read, bytes(STACK_FRAME), refresh)
        except ValueError:
            continue
        raise RuntimeError('accepted invalid frame')

    plan = list(cases())
    Path('images.bin').write_bytes(b'')
    Path('schedule.bin').write_bytes(b'')
    subprocess.run(['nasm', '-DHANDOFF', '-DDISPATCH', '-DSTACK', '-DSOAK=1',
                    '-DDELTA', f'-DPROBE={len(plan)}', '-I', str(HERE) + '/',
                    '-f', 'bin', HERE / 'guest.asm', '-o', 'swap.img'], check=True)
    with Path('swap.img').open('ab') as image:
        image.truncate(1024 * 1024)
    with subprocess.Popen(guest_args(), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          bufsize=0) as guest:
        try:
            previous = bytes(STACK_FRAME)
            for i, (request, expected) in enumerate(plan):
                if read_exact(guest.stdout, 1) != b'P' or guest.stdin.write(request) != len(request):
                    raise RuntimeError(f'probe handshake failed at {i}')
                refresh = i % 128 == 0
                reference = changed(previous, expected, refresh)
                wire = read_exact(guest.stdout, len(reference))
                full = read_exact(guest.stdout, STACK_FRAME)
                actual, size = frame_delta.receive(BytesIO(wire).read, previous, refresh)
                if wire != reference or size != len(wire) or actual != expected or full != expected:
                    raise RuntimeError(f'frame codec disagreement at {i}')
                previous = expected
            if guest.wait(timeout=5) != 33:
                raise RuntimeError('probe did not finish')
        finally:
            if guest.poll() is None:
                guest.kill()
    print(f'PASS: {len(plan)} guest frame transfers across all 50 words and full refresh')


if __name__ == '__main__':
    main()
