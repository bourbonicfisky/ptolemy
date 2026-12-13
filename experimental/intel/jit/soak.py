"""Long-lived cooperative guest and worker, checked against a full QEMU boot."""
from pathlib import Path
import os
import struct
import subprocess
import time

from handoff import HERE, STACK_FRAME, boot

# CALL [RSI+RDX*8] with two registered targets and one QEMU-only target.
# Index 32 reads a slot just beyond the JIT RAM window. The guest can
# read that slot. Both kinds of fallback leave the worker alive.
CALLER = bytes.fromhex('50 ff14d6 4883c007 59 c3')
PARTS = [(0, 10), (16, 24), (32, 37)]
PLAN = [(0, 0), (1, 1), (1, 0), (1, 1), (1, 32), (1, 0), (1, 2), (1, 1),
        (0, 0), (0, 1), (2, 0), (0, 0), (0, 2), (0, 32), (0, 1), (0, 0)]


def prepare(passes, delta=False):
    bodies = ('488d4711 480fc8 c3', '488d4717 480fc8 c3', '488d4717 48d1c0 c3')
    images = [(CALLER.ljust(16, b'\x90') + bytes.fromhex(body)).ljust(32, b'\x90')
              + bytes.fromhex('488d4705 c3') for body in bodies]
    Path('images.bin').write_bytes(b''.join(images))
    Path('schedule.bin').write_bytes(b''.join(
        struct.pack('<QHBB', 0x9000, i*len(images[i]), len(images[i]), index)
        for i, index in PLAN))
    subprocess.run(['nasm', '-DHANDOFF', '-DDISPATCH', '-DSTACK', '-DCALLBACK',
                    '-DTABLE', '-DREUSE', f'-DSOAK={passes}', *(['-DDELTA'] if delta else []), '-I', str(HERE) + '/',
                    '-f', 'bin', HERE / 'guest.asm', '-o', 'swap.img'], check=True)
    with Path('swap.img').open('ab') as image:
        image.truncate(1024 * 1024)
    return [(0x9000, images[i]) for i, _ in PLAN] * passes


def verify(frames):
    mask = (1 << 64) - 1
    previous = None
    for turn, (initial, result) in enumerate(frames):
        version, index = PLAN[turn % len(PLAN)]
        arg = struct.unpack_from('<Q', initial, 64)[0]
        if previous is not None and arg != previous:
            raise RuntimeError(f'broken feedback at turn {turn}')
        if index in (0, 32):
            x = (arg + (17 if version == 0 else 23)) & mask
            x = (x << 1 | x >> 63) if version == 2 else int.from_bytes(x.to_bytes(8, 'little'), 'big')
        else:
            x = arg + (5 if index == 1 else 9)
        x = (x + 7) & mask
        previous = ((x << 7) & mask) | (x >> 57)
        if struct.unpack_from('<Q', result, 8)[0] != previous:
            raise RuntimeError(f'wrong callback result at turn {turn}')


def run(calls, native, delta=False):
    stats = {}
    start = time.monotonic()
    options = dict(size=STACK_FRAME, segments=PARTS, reuse=True, period=len(PLAN), metrics=stats, delta=delta)
    if native:
        with subprocess.Popen(['./jit', '--linked-resident'], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, bufsize=0) as worker:
            try:
                frames, routes = boot(calls, worker, **options)
                worker.stdin.close()
                if worker.wait(timeout=5):
                    raise RuntimeError('resident worker failed')
            finally:
                if worker.poll() is None:
                    worker.kill()
    else:
        frames, routes = boot(calls, **options)
    elapsed = time.monotonic() - start
    verify(frames)
    name = "delta" if delta else "native" if native else "control"
    print(f'{name} {len(frames)} calls, {elapsed:.2f}s, '
          f'{stats["wire"]} COM1 bytes, {routes[:32]}', flush=True)
    return frames, routes, stats


def main():
    passes = int(os.environ.get('PT_JIT_PASSES', '16'))
    if not 1 <= passes <= 4096:
        raise ValueError('PT_JIT_PASSES must be 1..4096')
    calls = prepare(passes)
    control, _, _ = run(calls, False)
    full, routes, stats = run(calls, True)
    compact, compact_routes, reduced = run(prepare(passes, True), True, True)
    expected = 'CQCHFHUHCHUCUFHH' + 'HQCHFHUHCHUCUFHH' * (passes-1)
    if routes != expected or compact_routes != expected:
        raise RuntimeError('unexpected long-run dispatch route')
    for turn, (reference, normal, patched) in enumerate(zip(control, full, compact)):
        if reference != normal or reference != patched:
            raise RuntimeError(f'long-run frame mismatch at turn {turn}')
    if reduced['wire'] >= stats['wire'] or not reduced['compact']:
        raise RuntimeError('no frame traffic reduction')
    print(f'PASS: {len(full)} long-run QEMU continuations matched, '
          f'{reduced["compact"]} compact replies, {1-reduced["wire"]/stats["wire"]:.1%} fewer bytes',
          flush=True)


if __name__ == '__main__':
    main()
