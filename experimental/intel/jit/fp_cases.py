"""Compare SSE arithmetic results, untouched lanes and MXCSR against TCG."""
from statistics import median
import struct
from . import bench


def floating_point(compare, qemu, rounds):
    for suffix in ('sd', 'ss', 'pd', 'ps'):
        ops = [op + suffix for op in ('add', 'sub', 'mul')]
        double = suffix.endswith('d')
        lanes, fmt, raw = (2, 'd', 'Q') if double else (4, 'f', 'I')

        def vector(x):
            return struct.pack('<' + fmt * lanes, *([x] * lanes))

        def state(a, b, count=1):
            return struct.pack('<6Q', bench.SEED[0], count, *bench.SEED[2:]) + a + b + vector(1.0)

        # Use both register and memory sources, including a self-alias.
        # Save flags separately after each operation to catch sticky differences.
        body = ['mov ebx, 0x6000', 'movdqu [rbx+0xe0], xmm1']
        for i, op in enumerate(ops):
            src = 'xmm1' if i != 1 else '[abs 0x60e0]'
            body += ['movdqa xmm15, xmm0', 'ldmxcsr [rbx]',
                     f'{op} xmm15, {src}', f'stmxcsr [rbx+{0x10 + i*4}]',
                     f'movdqu [rbx+{0x30 + i*16}], xmm15']
        body += [f'{ops[2]} xmm2, xmm2', 'stmxcsr [rbx+0x20]']

        if suffix == 'sd':
            # Save the integer flags before the harness loop changes them.
            ops.append('ucomisd')
            body += ['ldmxcsr [rbx]', 'ucomisd xmm0, xmm1',
                     'pushfq', 'pop qword [rbx+0x70]', 'stmxcsr [rbx+0x78]',
                     'ucomisd xmm1, [abs 0x60e0]', 'pushfq',
                     'pop qword [rbx+0x08]', 'stmxcsr [rbx+0x24]']

        def check(a, b, flags):
            compare(qemu, [f'mov dword [abs 0x6000], {flags}', *body],
                    state(a, b), ops)

        for mode in range(4):
            for sticky in (0, 32):
                check(vector(1.25), vector(0.1), 0x1f80 | mode << 13 | sticky)
        mantissa = 52 if double else 23
        inf = (2047 if double else 255) << mantissa
        minimum = 1 << mantissa
        for bits in (0, 1 << (16//lanes*8 - 1), 1, minimum-1, minimum, minimum+1,
                     inf-1, inf, inf+1, inf+(minimum >> 1)):
            for lane in ({0, lanes-1} if suffix.startswith('p') else [0]):
                a = bytearray(vector(1.25))
                struct.pack_into('<'+raw, a, lane * (16//lanes), bits)
                check(a, vector(2.0 if bits >= inf-1 else 0.5), 0x1fa0)
        if suffix.startswith('p') or suffix == 'ss':
            # Check signed zero in arithmetic, including exact cancellation,
            # fallback in another lane and untouched high scalar lanes.
            for zero in (0.0, -0.0):
                for partner in (0.0, -0.0, -1.25, float('inf')):
                    check(vector(zero), vector(partner), 0x1fa0)
                for lane in range(lanes):
                    a = bytearray(vector(zero))
                    struct.pack_into('<' + raw, a, lane * (16//lanes), 1)
                    check(vector(-1.25), a, 0x1fa0)
                check(vector(zero), vector(-0.0), 0x3fa0)
            mixed = struct.pack('<' + fmt * lanes, *([1.25, -0.0] * (lanes // 2)))
            for flags in (0x1f80, 0x1fa0, 0x9fe0):
                check(mixed, vector(-0.1), flags)
                check(vector(-0.1), mixed, flags)
            compare(qemu, ['mov dword [abs 0x6000], 0x1fa0', *body],
                    state(vector(1.25), mixed)[:-16] + mixed, ops)
        if suffix == 'ss':
            # Preserve raw upper lanes even if they contain signaling NaNs.
            special = struct.pack('<4I', 0x80000000, inf+1, 1, 0x80000000)
            for flags in (0x1f80, 0x1fa0, 0x3fa0, 0x5fa0, 0x7fa0, 0x9fe0):
                check(special, vector(-1.25), flags)
                check(vector(-1.25), special, flags)
            for bits in (1, minimum-1, inf, inf+1):
                check(special, struct.pack('<I', bits) * lanes, 0x1fa0)
        # Exercise both sides of the native exponent bounds and cancellation.
        limit = 510 if double else 61
        bias = 1023 if double else 127
        low = (bias - limit) << mantissa
        high = (bias + limit + 1) << mantissa
        for bits in (low-1, low, high-1, high):
            value = struct.pack('<'+raw, bits) * lanes
            check(value, value, 0x1fa0)
            check(vector(-1.25), value, 0x1fa0)
        check(vector(-1.25), vector(1.25), 0x1fa0)
        for flags in (0x1fa0, 0x1fe0, 0x9fa0, 0x9fe0):
            check(vector(1.0), vector(1.0), flags)
            check(vector(0.5), struct.pack('<'+raw, 1) * lanes, flags)
        print(f'PASS: {suffix} guest state, rounding, sticky flags, exceptional inputs and aliases', flush=True)
        if not rounds:
            continue
        # Nontrivial finite recurrence. Inexact arithmetic sets the sticky flag.
        loop = [f'{ops[0]} xmm0, xmm1', f'{ops[2]} xmm0, xmm2',
                f'{ops[1]} xmm0, xmm1'] * 4
        initial = state(vector(1.25), vector(0.1), 300000)[:-16] + vector(1.0000001)
        stock, native = [], []
        for i in range(rounds):
            a, b = compare(qemu, loop, initial, ops[:3], i % 2)
            stock.extend(a)
            native.extend(b)
            print(suffix, 'warm ns', a, b, flush=True)
        print(f'{suffix} 300000 iterations: TCG {median(stock)/1e6:.2f} ms, '
              f'Ptolemy {median(native)/1e6:.2f} ms, {median(stock)/median(native):.2f}x', flush=True)
