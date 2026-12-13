"""Compare repeated linked calls with identical x86 execution under QEMU."""
from pathlib import Path
import os
import struct
import subprocess
import time

from handoff import HERE, STACK_FRAME, boot
from soak import compare
from test_function_flags import reference


def program(version):
    # CALL through an eight-entry table. The alternate table contains a
    # guest-only callee at index 5. Version 1 faults after CALL at index 4.
    call = bytes.fromhex('ff54d6') + bytes([64 if version == 2 else 0])
    load = bytes.fromhex('4c8b84d3 e0000000') if version == 1 else b'\x90' * 8
    # Advance and wrap the index. Pass this return value to the next call.
    tail = bytes.fromhex('488d5201 83e207 4883c007 4889c7 c3')
    body = (call + load + tail).ljust(32, b'\x90')
    first = bytes.fromhex('488d4711 480fc8 c3')
    second = bytes.fromhex('488d4705 c3')
    return body + first.ljust(16, b'\x90') + second


IMAGES = [program(i) for i in range(3)]
PARTS = [(0, 27), (32, 40), (48, 53)]
MASK = (1 << 64) - 1


def prepare(plan, passes):
    Path('images.bin').write_bytes(b''.join(IMAGES))
    Path('schedule.bin').write_bytes(b''.join(
        struct.pack('<QHBB', 0x9000, version*53, 53, count) for version, count in plan))
    subprocess.run(['nasm', '-DHANDOFF', '-DDISPATCH', '-DSTACK', '-DCALLBACK', '-DTABLE',
                    '-DREUSE', '-DBATCH', '-DDELTA', f'-DSOAK={passes}', '-I', str(HERE) + '/',
                    '-f', 'bin', HERE / 'guest.asm', '-o', 'swap.img'], check=True)
    with Path('swap.img').open('ab') as image:
        image.truncate(1024 * 1024)


def step(frame, version):
    ram = STACK_FRAME - 256
    index = struct.unpack_from('<Q', frame, 24)[0]
    arg = struct.unpack_from('<Q', frame, 64)[0]
    if version == 2 and index == 5:
        value = arg + 9
    elif index & 1:
        value = int.from_bytes(((arg + 17) & MASK).to_bytes(8, 'little'), 'big')
    else:
        value = arg + 5
    flags, result = reference('add', value & MASK, 7, 64, 2)
    struct.pack_into('<QQ', frame, 0, flags, result)
    struct.pack_into('<Q', frame, 24, (index+1) % 8)
    struct.pack_into('<Q', frame, 64, result)
    struct.pack_into('<Q', frame, ram+240, 0x9004)
    if version == 1:
        # The fixture initializes one word outside the worker window.
        word = frame[ram+224+index*8:ram+232+index*8] if index < 4 else struct.pack('<Q', 123)
        frame[40:48] = word


def run(plan, passes, native):
    schedule = plan * passes
    calls = [(0x9000, IMAGES[v]) for v, _ in schedule]
    metrics = {}
    options = dict(size=STACK_FRAME, segments=PARTS, reuse=True, delta=True, metrics=metrics,
                   batches=[n for _, n in schedule])
    start = time.monotonic()
    if native:
        with subprocess.Popen(['./jit', '--linked-batch'], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, bufsize=0) as worker:
            try:
                frames, routes = boot(calls, worker, **options)
                worker.stdin.close()
                if worker.wait(timeout=5):
                    raise RuntimeError('batch worker failed')
            finally:
                if worker.poll() is None:
                    worker.kill()
    else:
        frames, routes = boot(calls, **options)
    elapsed = time.monotonic() - start
    print(f'{"worker" if native else "control"} {len(frames)} handoffs, '
          f'{metrics["wire"]} bytes, {elapsed:.3f}s, {routes[:24]}', flush=True)
    metrics["seconds"] = elapsed
    return frames, routes, metrics


def check(plan, passes, reference_frames=None):
    prepare(plan, passes)
    control, _, _ = run(plan, passes, False)
    native, routes, metrics = run(plan, passes, True)
    previous = None
    position = 0
    for turn, (version, count) in enumerate(plan * passes):
        entry, result = control[turn]
        compare(turn, 'entry', entry, native[turn][0])
        compare(turn, 'continuation', result, native[turn][1])
        if previous is not None:
            compare(turn, 'feedback', previous, entry)
        if reference_frames is not None:
            compare(turn, 'single entry', reference_frames[position][0], entry)
            compare(turn, 'single result', reference_frames[position+count-1][1], result)
        position += count
        done, returned = metrics['prefixes'][turn]
        frame = bytearray(entry)
        stop = count
        for i in range(count):
            index = struct.unpack_from('<Q', frame, 24)[0]
            if stop == count and ((version == 1 and index >= 4) or (version == 2 and index == 5)):
                stop = i
            step(frame, version)
            if i+1 == done:
                compare(turn, 'committed prefix', frame, returned)
        compare(turn, 'modeled result', frame, result)
        previous = result
        route = ('F' if version == 1 else 'U') if stop < count else (
            'C' if turn == 0 or plan[(turn-1) % len(plan)][0] != version else 'H')
        if done != stop or routes[turn] != route:
            raise RuntimeError(f'turn {turn} expected {route}/{stop}, got {routes[turn]}/{done}')
    return control, metrics


def main():
    # Include a failure at the first invocation and another at the last.
    recovery = [(0, 4), (1, 4), (1, 5), (2, 3), (2, 6), (0, 2),
                (1, 8), (1, 8), (2, 8), (2, 8), (0, 64), (0, 8)]
    _, recovery_stats = check(recovery, 8)
    if not {0, 4, 5, 64}.issubset({n for n, _ in recovery_stats['prefixes']}):
        raise RuntimeError('incomplete recovery coverage')
    print('PASS: partial and zero completion, fallback and cached recovery', flush=True)

    # Same x86 bytes, inputs and callback count at every width. Check every
    # batch boundary against the corresponding single-call QEMU frame.
    groups = int(os.environ.get('PT_JIT_BATCH_GROUPS', '4'))
    if not 1 <= groups <= 512:
        raise ValueError('PT_JIT_BATCH_GROUPS must be 1..512')
    total = 256 * groups
    singles = None
    for width in (1, 4, 16, 64):
        rows = [(0, width)] * 4
        frames, metrics = check(rows, total // (4*width), singles)
        if width == 1:
            singles = frames
            baseline = metrics['wire']
        elif metrics['wire'] >= baseline:
            raise RuntimeError('batching failed to reduce serial traffic')
        print(f'PASS: {total} callbacks, width {width}, {metrics["wire"]} bytes, '
              f'{metrics["seconds"]:.3f}s including boot, '
              f'{1-metrics["wire"]/baseline:.1%} fewer bytes', flush=True)


if __name__ == '__main__':
    main()
