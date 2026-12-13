"""Compare identical x86-64 kernels on Ptolemy and single-vCPU Core 2 TCG."""
import os
from pathlib import Path
from statistics import median
import struct
import subprocess
import zlib

from in_process import HERE, initial_frame, native, oracle
from soak import compare

MASK = (1 << 32) - 1
LONG = (1 << 64) - 1
# Name, outer invocations, useful units per invocation, unit.
CASES = [('XORSHIFT', 256000, 64, 'values'), ('QUARTER', 256000, 32, 'quarter-rounds'),
         ('CRC32', 12500, 128, 'bytes'), ('DOT', 1000000, 8, 'products'),
         ('VECTOR', 1000000, 128, 'bytes')]


def group_size(name):
    return 2 if name == 'CRC32' else 32


def build(name, rounds=32):
    subprocess.run(['nasm', '-f', 'bin', '-D'+name, f'-DROUNDS={rounds}', f'-DGROUP={group_size(name)}',
                    HERE / 'cpu.asm', '-o', 'cpu.bin'], check=True)
    code = Path('cpu.bin').read_bytes()
    state = initial_frame()
    struct.pack_into('<6Q', state, 8, 0x11111111, 0, 0x01020304, 0x6000, 0x9b8d6f43, 0x01234567)
    if name == 'CRC32':
        struct.pack_into('<Q', state, 8, MASK)
        struct.pack_into('<Q', state, 40, 0xedb88320)
    state[80:112] = bytes(32)
    state[144:272] = bytes((i*73 + 41) & 255 for i in range(128))
    return code, state


def model(name, state, calls):
    a, _, b, _, c, d = struct.unpack_from('<6Q', state, 8)
    block = state[144:272]
    if name == 'XORSHIFT':
        for _ in range(64*calls):
            a ^= (a << 13) & LONG
            a ^= a >> 7
            a ^= (a << 17) & LONG
        return 8, struct.pack('<Q', a)
    if name == 'QUARTER':
        def rol(x, n):
            return ((x << n) & MASK) | (x >> (32-n))
        for _ in range(32*calls):
            for left, right in ((16, 12), (8, 7)):
                a = (a+b) & MASK
                d = rol(d ^ a, left)
                c = (c+d) & MASK
                b = rol(b ^ c, right)
        return 8, struct.pack('<6Q', a, 0, b, 0x6000, c, d)
    if name == 'CRC32':
        crc = 0
        for _ in range(calls):
            crc = zlib.crc32(block, crc)
        return 8, struct.pack('<Q', crc ^ MASK)
    if name == 'DOT':
        x = struct.unpack('<16Q', block)
        dot = sum(i*j for i, j in zip(x[:8], x[8:]))
        return 24, struct.pack('<Q', (b + dot*calls) & LONG)
    if name == 'VECTOR':
        lanes = struct.unpack('<32I', block)
        sums, weighted = [], []
        for i in range(4):
            lane = lanes[i::4]
            sums.append((sum(lane)*calls) & MASK)
            weighted.append((sum((8-j)*x for j, x in enumerate(lane))*calls
                             + 4*calls*(calls-1)*sum(lane)) & MASK)
        return 80, struct.pack('<8I', *sums, *weighted)
    raise ValueError(name)


def long_answer(name, state, calls):
    # Generated once with model(name, state, 256000). Keep millions of
    # Python iterations out of the launch sequence between timed boots.
    if calls == 256000 and name == 'XORSHIFT':
        return 8, struct.pack('<Q', 0xb8502c20ab098682)
    if calls == 256000 and name == 'QUARTER':
        return 8, struct.pack('<6Q', 0xf27153b5, 0, 0xf87f1bcb, 0x6000, 0x5b539abb, 0xe8b5ce4e)
    return model(name, state, calls)


def execute(code, state, calls, reverse=False, group=1):
    size = len(code[:256].rstrip(b'\x90'))
    if calls % group or size > 192:
        raise ValueError('invalid kernel size or group')
    calls //= group
    parts = [(0, size)]
    entry = 0x9000
    if group > 1:
        parts.append((256, len(code)))
        entry = 0x9100

    def jit():
        return native(code, parts, state, calls, 64, entry)
    if reverse:
        actual, arm = jit()
    expected, tcg = oracle(code, state, calls, entry)
    if not reverse:
        actual, arm = jit()
    compare(calls, 'CPU benchmark', expected, actual)
    return actual, arm, tcg


def main():
    rounds = int(os.environ.get('PT_CPU_ROUNDS', '1'))
    if not 1 <= rounds <= 10:
        raise ValueError('PT_CPU_ROUNDS must be 1..10')
    # Known ChaCha quarter-round vector, separate from the timing loop.
    frame, _, _ = execute(*build('QUARTER', 1), 1)
    if struct.unpack_from('<6Q', frame, 8) != (0xea2a92f4, 0, 0xcb1cf8ce, 0x6000, 0x4581472e, 0x5881c4bb):
        raise RuntimeError('quarter-round vector failed')
    workloads = {}
    results = {}
    for name, calls, units, label in CASES:
        code, state = build(name)
        for count, group in ((1, 1), (3, 1), (group_size(name), group_size(name))):
            frame, _, _ = execute(code, state, count, group=group)
            offset, answer = model(name, state, count)
            if frame[offset:offset+len(answer)] != answer:
                raise RuntimeError(f'{name} model mismatch')
        workloads[name] = code, state
        for mode in ('direct', 'grouped'):
            results[name, mode] = [], []
        print(f'PASS: {name} reference and QEMU checks', flush=True)
    for trial in range(rounds):
        offset = trial % len(CASES)
        for name, calls, units, label in CASES[offset:]+CASES[:offset]:
            state = workloads[name][1]
            modes = [('direct', 1), ('grouped', group_size(name))]
            for mode, group in (reversed(modes) if trial % 2 else modes):
                frame, arm, tcg = execute(*workloads[name], calls, trial % 2, group)
                start, answer = long_answer(name, state, calls)
                if frame[start:start+len(answer)] != answer:
                    raise RuntimeError(f'{name} long run mismatch')
                # The wrapper consumes EDI and writes a return address,
                # but must leave the useful arithmetic result unchanged.
                if group == 1:
                    direct = frame[8:56] + frame[80:144]
                else:
                    grouped = frame[8:56] + frame[80:144]
                print(f'{name} {mode} ns JIT {list(arm)} TCG {tcg}', flush=True)
                results[name, mode][0].extend(arm)
                results[name, mode][1].extend(tcg)
            if direct != grouped:
                raise RuntimeError(f'{name} wrapper changed the result')
    for name, calls, units, label in CASES:
        for mode in ('direct', 'grouped'):
            arm, tcg = map(median, results[name, mode])
            print(f'PASS: {name} {mode} {calls*units} {label}, JIT {arm/1e6:.3f} ms, '
                  f'QEMU {tcg/1e6:.3f} ms, {tcg/arm:.2f}x')


if __name__ == '__main__':
    main()
