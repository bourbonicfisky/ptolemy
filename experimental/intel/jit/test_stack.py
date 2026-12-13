"""Independent oracle for nested register saves and local CALL return addresses."""
import random
import struct
import subprocess

from handoff import FRAME, RAM_OFFSET

# The wire order differs from the ModRM numbering.
REGS = (0, 1, 2, 3, 8, 9, 6, 7)


def stack_op(op, reg):
    return (b'\x41' if reg >= 8 else b'') + bytes([op + (reg & 7)])


def program(rng, depth, base, initial):
    # Every level pushes a value, calls the next level and pops into
    # another register. The innermost level also gets a data slot.
    code = bytearray()
    result = bytearray(initial)
    sp = RAM_OFFSET + 248
    saved = []
    for level in range(depth):
        src, dst = rng.sample(REGS, 2)
        code.extend(stack_op(0x50, src))
        pop = stack_op(0x58, dst)
        value = struct.unpack_from('<Q', initial, 8 + 8 * REGS.index(src))[0]
        sp -= 8
        struct.pack_into('<Q', result, sp, value)
        saved.append((dst, value))
        if level + 1 < depth:
            code.extend(b'\xe8' + struct.pack('<i', len(pop) + 1))
            sp -= 8
            struct.pack_into('<Q', result, sp, base + len(code))
        code.extend(pop + b'\xc3')
    for dst, value in reversed(saved):
        struct.pack_into('<Q', result, 8 + 8 * REGS.index(dst), value)
    return code, result


def main():
    rng = random.Random(106)
    requests = bytearray()
    expected = bytearray()
    for turn in range(256):
        depth = 1 + turn % 8
        base = (0xffffffff00000000 if turn & 1 else 0) + 0x9000
        initial = bytearray(rng.getrandbits(8) for _ in range(FRAME))
        struct.pack_into('<Q', initial, 0, 2 | (rng.getrandbits(12) & 0x8d5))
        code, result = program(rng, depth, base, initial)
        for route in (b'C', b'H'):
            requests.extend(struct.pack('<BQ', len(code), base) + initial + code)
            expected.extend(route + result)
    output = subprocess.check_output(['./jit', '--stack'], input=requests, timeout=10)
    if output != expected:
        mismatch = next((i for i, (x, y) in enumerate(zip(output, expected)) if x != y),
                        min(len(output), len(expected)))
        raise RuntimeError(f'stack mismatch at request {mismatch // (FRAME+1)} byte {mismatch % (FRAME+1)}')
    print('PASS: 512 generated stack frames across depths 1 to 8')


if __name__ == '__main__':
    main()
