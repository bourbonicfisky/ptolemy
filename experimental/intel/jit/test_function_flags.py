"""Independent arithmetic checks for the whole-function worker."""
import random
import struct
import subprocess

from handoff import FRAME


def reference(op, a, b, bits, initial):
    mask = (1 << bits) - 1
    sign = 1 << (bits - 1)

    def signed(value):
        return (value ^ sign) - sign

    x, y = (0, a) if op == 'neg' else (a, b & mask)
    raw = x + y if op == 'add' else x - y
    result = raw & mask
    full = signed(x) + signed(y) if op == 'add' else signed(x) - signed(y)
    flags = 2
    flags |= initial & 1 if op == 'dec' else int(raw < 0 or raw > mask)
    flags |= 4 if bin(result & 255).count('1') % 2 == 0 else 0
    flags |= (x ^ y ^ result) & 16
    flags |= 64 if not result else 0
    flags |= 128 if result & sign else 0
    flags |= 2048 if not -sign <= full < sign else 0
    return flags, a if op == 'cmp' else result


def main():
    rng = random.Random(106)
    requests = bytearray()
    cases = []
    for bits in (32, 64):
        sign = 1 << (bits - 1)
        boundary = [0, 1, 15, 16, 127, 128, sign-1, sign, sign+1, 2*sign-2, 2*sign-1]
        for op, encoding in [('add', '83c0'), ('cmp', '83f8'), ('neg', 'f7d8'), ('dec', 'ffc8')]:
            immediate = op in ('add', 'cmp')
            base = (b'\x48' if bits == 64 else b'') + bytes.fromhex(encoding)
            for a in boundary + [rng.getrandbits(bits) for _ in range(200)]:
                for b in ([-128, -1, 0, 1, 127] if immediate else [1]):
                    flags = 2 | rng.getrandbits(1)
                    code = base + (bytes([b & 255]) if immediate else b'') + b'\xc3'
                    requests.extend(bytes([len(code)]) + struct.pack('<QQ', flags, a)
                                    + bytes(FRAME-16) + code)
                    cases.append((op, a, b, bits, flags))
    output = subprocess.check_output(['./jit', '--function'], input=requests, timeout=10)
    if len(output) != len(cases) * (FRAME+1):
        raise RuntimeError('incomplete arithmetic response')
    for index, case in enumerate(cases):
        start = index * (FRAME+1)
        actual = struct.unpack_from('<QQ', output, start+1)
        expected = reference(*case)
        if output[start] not in b'CH' or actual != expected:
            raise RuntimeError((case, expected, actual))
    print(f'PASS: {len(cases)} whole-function flag and result comparisons')


if __name__ == '__main__':
    main()
