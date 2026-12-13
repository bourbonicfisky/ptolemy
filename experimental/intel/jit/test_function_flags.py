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


def check_bswap():
    # Serialized GPR order differs from the x86 register numbers.
    regs = (0, 1, 2, 3, 8, 9, 6, 7)
    rng = random.Random(106)
    requests, expected = bytearray(), bytearray()
    for width in (4, 8):
        for reg in range(16):
            rex = 0x40 | (8 if width == 8 else 0) | (reg >> 3)
            code = bytes([rex, 0x0f, 0xc8 + (reg & 7), 0xc3])
            for trial in range(16):
                frame = bytearray(rng.getrandbits(8) for _ in range(FRAME))
                struct.pack_into('<Q', frame, 0, 2 | (rng.getrandbits(12) & 0x8d5))
                requests.extend(bytes([len(code)]) + frame + code)
                if reg not in regs:
                    expected.extend(b'U')
                    continue
                offset = (regs.index(reg)+1) * 8
                frame[offset:offset+8] = frame[offset:offset+width][::-1] + bytes(8-width)
                expected.extend((b'H' if trial else b'C') + frame)
    output = subprocess.check_output(['./jit', '--function'], input=requests, timeout=10)
    if output != expected:
        raise RuntimeError('BSWAP result, register isolation, flags or rejection mismatch')
    print('PASS: 256 BSWAP frames and 256 unsupported-register rejections')


def check_shifts():
    regs = (0, 1, 2, 3, 8, 9, 6, 7)
    rng = random.Random(1064)
    requests = bytearray()
    answers = []
    for bits in (32, 64):
        mask = (1 << bits) - 1
        for reg in range(16):
            rex = 0x40 | (8 if bits == 64 else 0) | (reg >> 3)
            for group in (0, 1, 4, 5):
                for raw in (None, 0, 1, 2, 7, bits-1, bits, bits+1, 255):
                    amount = 1 if raw is None else raw & (bits-1)
                    code = bytes([rex, 0xd1 if raw is None else 0xc1,
                                  0xc0 | group << 3 | (reg & 7)])
                    if raw is not None:
                        code += bytes([raw])
                    # ADD reg,reg consumes the result and replaces all flags.
                    code += bytes([rex | (4 if reg >= 8 else 0), 1, 0xc0 | (reg & 7)*9, 0xc3])
                    frame = bytearray(rng.randbytes(FRAME))
                    struct.pack_into('<Q', frame, 0, 0xad7)
                    requests.extend(bytes([len(code)]) + frame + code)
                    if not amount or reg not in regs:
                        answers.append(None)
                        continue
                    offset = 8*(regs.index(reg)+1)
                    x = struct.unpack_from('<Q', frame, offset)[0] & mask
                    value = {0: (x << amount) | (x >> (bits-amount)),
                             1: (x >> amount) | (x << (bits-amount)),
                             4: x << amount, 5: x >> amount}[group] & mask
                    flags, result = reference('add', value, value, bits, 0xad7)
                    struct.pack_into('<Q', frame, 0, flags | 0x200)
                    struct.pack_into('<Q', frame, offset, result)
                    answers.append(frame)
    # Reject live shift flags, incomplete immediates, memory operands,
    # unsupported groups and a DEC that would preserve carry.
    for raw in ('48c1e0', '48c1e003c3', '48d1e0ffc9c3', '48d1e07200c3',
                '48c123014831c0c3', '48d1f84831c0c3', '48c1c00348c3'):
        code = bytes.fromhex(raw)
        requests.extend(bytes([len(code)]) + bytes(FRAME) + code)
        answers.append(None)
    reply = subprocess.check_output(['./jit', '--function'], input=requests, timeout=15)
    pos = 0
    for i, answer in enumerate(answers):
        if answer is None:
            if reply[pos:pos+1] != b'U':
                raise RuntimeError(f'accepted illegal shift {i}')
        else:
            if reply[pos:pos+1] not in (b'C', b'H') or reply[pos+1:pos+1+FRAME] != answer:
                raise RuntimeError(f'shift and add mismatch {i}')
            pos += FRAME
        pos += 1
    if pos != len(reply):
        raise RuntimeError('unexpected shift output')
    print(f'PASS: {len(answers)} shift and rotate cases including {answers.count(None)} rejections')


def main():
    check_shifts()
    check_bswap()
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
