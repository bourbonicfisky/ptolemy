"""Time resident linked execution with one input and one final state transfer."""
import os
from pathlib import Path
import random
import statistics
import struct
import subprocess

from batch import IMAGES, PARTS, step
from bench import debug_samples, HERE
from handoff import STACK_FRAME, compile_array_caller, compile_caller
from soak import compare


def initial_frame():
    frame = bytearray(random.Random(106).randbytes(STACK_FRAME))
    struct.pack_into('<Q', frame, 0, 2)
    struct.pack_into('<QQ', frame, 24, 0, 0x6000)
    struct.pack_into('<Q', frame, 56, 0x6000)
    struct.pack_into('<16Q', frame, STACK_FRAME-256, *([0x9030, 0x9020] * 8))
    struct.pack_into('<Q', frame, STACK_FRAME-256+104, 0x90f0)
    struct.pack_into('<Q', frame, STACK_FRAME-8, 0x8080)
    return frame


def oracle(code, initial, calls, entry=0x9000):
    Path('images.bin').write_bytes(code)
    Path('schedule.bin').write_bytes(initial)
    subprocess.run(['nasm', '-DHANDOFF', '-DDISPATCH', f'-DTIMED={calls}',
                    f'-DIMAGE_BYTES={len(code)}', f'-DENTRY={entry}', '-I', str(HERE) + '/', '-f', 'bin',
                    HERE / 'guest.asm', '-o', 'boot.img'], check=True)
    with Path('boot.img').open('ab') as image:
        image.truncate(1024 * 1024)
    return debug_samples(STACK_FRAME)


def request(code, parts, initial, calls, quantum, entry=0x9000):
    data = struct.pack('<IQBB', calls, entry, quantum, len(parts))
    for start, stop in parts:
        data += struct.pack('<QB', 0x9000+start, stop-start) + code[start:stop]
    return data + initial


def check_rejections(initial):
    good = request(IMAGES[0], PARTS, initial, 65, 64)
    invalid = [good[:i] for i in (0, 3, 11, 12, 13, 14, 22, 30, len(good)-1)]
    invalid += [good+b'!', request(IMAGES[0], PARTS * 2, initial, 1, 64),
                request(IMAGES[0], PARTS[:1]*2, initial, 1, 64)]
    invalid += [request(IMAGES[0], PARTS, initial, calls, quantum)
                for calls, quantum in ((0, 1), (16777217, 1), (1, 0), (1, 65))]
    for i, data in enumerate(invalid):
        result = subprocess.run(['./jit', '--in-process'], input=data, capture_output=True, timeout=5)
        if result.returncode != 2 or result.stdout:
            raise RuntimeError(f'invalid in-process request {i} accepted')
    # Failed invocations must not produce a timing sample. Check the
    # completed count across polls before and after the failure.
    for version, stop in ((1, 4), (2, 5)):
        for quantum in (1, 3, 64):
            data = request(IMAGES[version], PARTS, initial, 65, quantum)
            result = subprocess.run(['./jit', '--in-process'], input=data, capture_output=True, timeout=5)
            if (result.returncode != 3 or result.stdout or
                    f'after {stop} calls'.encode() not in result.stderr):
                raise RuntimeError(f'bad stop at {stop} in quantum {quantum}: {result.stderr!r}')
    print(f'PASS: {len(invalid)} invalid in-process records and six partial exits')


def native(code, parts, initial, calls, quantum, entry=0x9000):
    data = request(code, parts, initial, calls, quantum, entry)
    output = subprocess.check_output(['./jit', '--in-process'], input=data, timeout=30)
    if len(output) != 40+STACK_FRAME:
        raise RuntimeError('incomplete native samples')
    return output[40:], struct.unpack_from('<5Q', output)


def grouped(label, code, parts, initial, count, single):
    # Both engines execute the same x86 loop, including counter saves,
    # nested CALL, DEC and JNZ. Amortize the outer harness over 64 calls.
    # At 0x910e the direct CALL must land at 0x9000.
    loop = (bytes.fromhex('45 31c9 4983c140 4151 e8') + struct.pack('<i', -0x10e)
            + bytes.fromhex('4159 49ffc9 75f2 c3'))
    image = code.ljust(256, b'\x90') + loop
    directory = parts + [(256, len(image))]
    groups = max(1, count // 64)
    for runs in dict.fromkeys((1, groups)):
        expected, tcg = oracle(image, initial, runs, 0x9100)
        result, times = native(image, directory, initial, runs, 64, 0x9100)
        compare(runs, label + ' shared loop', expected, result)
        if runs == 1 and result[8:16] != single[8:16]:
            raise RuntimeError(f'{label} shared loop changed the 64th return value')
        if runs == groups:
            calls = runs * 64
            print(f'  samples (ns) native {list(times)}, QEMU {tcg}')
            print(f'PASS: {label} shared loop {calls} calls, '
                  f'native {statistics.median(times)/calls:.2f} ns/call, '
                  f'QEMU {statistics.median(tcg)/calls:.2f} ns/call', flush=True)


def main():
    count = int(os.environ.get('PT_JIT_TIMED_CALLS', '1000000'))
    if not 1 <= count <= 16777216:
        raise ValueError('PT_JIT_TIMED_CALLS must be 1..16777216')
    initial = initial_frame()
    check_rejections(initial)
    workloads = [('table', IMAGES[0], PARTS, initial)]
    for mode in ('Oz', 'O2'):
        code, wrap = compile_caller(mode)
        mix = 32 if mode == 'O2' else 20
        workloads.append((mode, code, [(0, 20), (mix, mix+8), (wrap, len(code))], initial))
        # Preserve the array pointer and count, then feed the return value
        # into the next sum. Thirteen words exercise the scalar remainder.
        adapter = bytes.fromhex('56 57 52 e808000000 5a 5f 5e 4889c2 c3 90')
        code = adapter + compile_array_caller(mode)
        array = initial.copy()
        struct.pack_into('<QQ', array, 56, 13, 0x6000)
        start = 32 if mode == 'O2' else 31
        workloads.append(('sum-'+mode, code, [(0, 15), (16, 31), (start, len(code))], array))
    for label, code, parts, initial in workloads:
        for calls in dict.fromkeys((1, 63, 64, 65, count)):
            expected, tcg = oracle(code, initial, calls)
            if calls == 64:
                single = expected
            if label == 'table' and calls <= 65:
                model = initial.copy()
                for _ in range(calls):
                    step(model, 0)
                compare(calls, 'table oracle', model, expected)
            if label.startswith('sum-') and calls <= 65:
                x = struct.unpack_from('<Q', initial, 24)[0]
                total = sum(struct.unpack_from('<13Q', initial, STACK_FRAME-256))
                mask = (1 << 64)-1
                for _ in range(calls):
                    x = (int.from_bytes(((x+total) & mask).to_bytes(8, 'little'), 'big') + 7) & mask
                if x != struct.unpack_from('<Q', expected, 8)[0]:
                    raise RuntimeError('array feedback mismatch')
            for quantum in (1, 64):
                result, times = native(code, parts, initial, calls, quantum)
                compare(calls, f'{label} quantum {quantum}', expected, result)
                if calls == count:
                    print(f'  samples (ns) native {list(times)}, QEMU {tcg}')
                    print(f'PASS: {label} {calls} calls, quantum {quantum}, '
                          f'native {statistics.median(times)/calls:.2f} ns/call, '
                          f'QEMU {statistics.median(tcg)/calls:.2f} ns/call', flush=True)

        grouped(label, code, parts, initial, count, single)


if __name__ == '__main__':
    main()
