"""Independent oracle for nested register saves and local CALL return addresses."""
import random
import struct
import subprocess

from handoff import STACK_FRAME as FRAME

RAM_OFFSET = FRAME - 256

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


def check_locals():
    # Cross all frame sizes with all aligned disp8 positions. A positive
    # displacement must stay below the return PC, a negative one above 0x6080.
    rng = random.Random(106)
    requests, cases = bytearray(), []
    for size in range(0, 121, 8):
        allocate = bytes([0x48, 0x83, 0xec, size]) if size else b''
        release = bytes([0x48, 0x83, 0xc4, size]) if size else b''
        for width in (4, 8):
            for disp in range(-120, 120, width):
                frame = bytearray(rng.getrandbits(8) for _ in range(FRAME))
                struct.pack_into('<Q', frame, 0, 0xad7)
                # Store R8 and load R9, with nonzero initial upper halves.
                rex = 0x4c if width == 8 else 0x44
                store = bytes([rex, 0x89, 0x44, 0x24, disp & 255])
                load = bytes([rex, 0x8b, 0x4c, 0x24, disp & 255])
                code = allocate + store + load + release + b'\xc3'
                requests.extend(struct.pack('<BQ', len(code), 0x9000) + frame + code)
                offset = 248 - size + disp
                if offset < 128 or offset + width > 248:
                    response = b'F'
                else:
                    frame[RAM_OFFSET+offset:RAM_OFFSET+offset+width] = frame[40:40+width]
                    frame[48:56] = frame[40:40+width] + bytes(8-width)
                    if size:
                        # ADD RSP,size ends at 0x60f8. Only bit 1 and IF remain.
                        struct.pack_into('<Q', frame, 0, 0x202)
                    response = b'C' + frame
                cases.append((size, width, disp, response))
    output = subprocess.check_output(['./jit', '--stack'], input=requests, timeout=10)
    pos = 0
    for size, width, disp, expected in cases:
        if output[pos:pos+len(expected)] != expected:
            raise RuntimeError(f'local mismatch for frame {size}, width {width}, offset {disp}')
        pos += len(expected)
    if pos != len(output):
        raise RuntimeError('unexpected extra stack output')
    print(f'PASS: {len(cases)} local access and red-zone boundary cases')


def check_frame_pointer():
    # Deliberately vary incoming RBP, including values that miss the RAM window.
    # The top sixteen bytes below the saved PC are allocated data slots.
    rng = random.Random(106)
    requests, cases = bytearray(), []
    for width in (4, 8):
        rex = bytes([0x4c if width == 8 else 0x44])
        for disp in (-128, -8, 0, 127):
            code = (b'\x50\x50' + rex + bytes([0x89, 0x45, disp & 255])
                    + rex + bytes([0x8b, 0x4d, disp & 255]) + b'\x58\x58\xc3')
            previous = None
            for addr in [*range(0x6078, 0x6108), 0, (1 << 64)-1, 0xffffffff00006080]:
                frame = bytearray(rng.getrandbits(8) for _ in range(FRAME))
                struct.pack_into('<Q', frame, 0, 0xad7)
                struct.pack_into('<Q', frame, 72, (addr - disp) & ((1 << 64)-1))
                requests.extend(struct.pack('<BQ', len(code), 0x9000) + frame + code)
                if 0x6080 <= addr < 0x60f8 and addr % width == 0:
                    frame[-24:-8] = frame[8:16] * 2
                    offset = RAM_OFFSET + addr - 0x6000
                    frame[offset:offset+width] = frame[40:40+width]
                    frame[48:56] = frame[40:40+width] + bytes(8-width)
                    frame[8:16] = frame[-16:-8]
                    response = (b'H' if previous else b'C') + frame
                else:
                    response = b'F'
                previous = code
                cases.append((addr, disp, width, response))
    output = subprocess.check_output(['./jit', '--stack'], input=requests, timeout=10)
    position = 0
    for addr, disp, width, response in cases:
        if output[position:position+len(response)] != response:
            raise RuntimeError(f'RBP mismatch at {addr:#x}, displacement {disp}, width {width}')
        position += len(response)
    if position != len(output):
        raise RuntimeError('unexpected extra frame-pointer output')
    print(f'PASS: {len(cases)} RBP accesses across alignment and address boundaries')


def check_epilogues():
    # PUSH saves and MOV establishes RBP. Extra PUSH instructions allocate
    # locals without touching the incoming flags. Each teardown must discard
    # exactly those locals and restore the original 64-bit RBP.
    rng = random.Random(106)
    requests, expected = bytearray(), bytearray()
    for setup in (b'\x48\x89\xe5', b'\x48\x8b\xec'):
        for teardown in (b'\xc9', b'\x48\x89\xec\x5d', b'\x48\x8b\xe5\x5d'):
            for depth in range(15):
                code = b'\x55' + setup + b'\x50' * depth + teardown + b'\xc3'
                for route in (b'C', b'H'):
                    frame = bytearray(rng.getrandbits(8) for _ in range(FRAME))
                    struct.pack_into('<Q', frame, 0, 2 | (rng.getrandbits(12) & 0x8d5))
                    requests.extend(struct.pack('<BQ', len(code), 0x9000) + frame + code)
                    frame[-16:-8] = frame[72:80]
                    frame[-16-8*depth:-16] = frame[8:16] * depth
                    expected.extend(route + frame)
    output = subprocess.check_output(['./jit', '--stack'], input=requests, timeout=10)
    if output != expected:
        raise RuntimeError('frame teardown, flags or stack contents mismatch')
    print('PASS: 180 frame teardown cases across 15 stack depths')


def check_indirect_tables():
    # CALL/JMP [base + index*scale + disp]. Try a valid target, an interior
    # byte, an out-of-window load, then a second valid target on a cache hit.
    requests, cases = bytearray(), []
    rng = random.Random(106)
    pc = 0xffffffff00009000
    for base in REGS:
        for index in REGS:
            for shift in range(4):
                scale = 1 << shift
                sib = (shift << 6) | ((index & 7) << 3) | (base & 7)
                rex = 0x40 | ((index >> 3) << 1) | (base >> 3)
                prefix = bytes([rex]) if rex != 0x40 else b''
                for mode, disp in enumerate((0, -73, 8192)):
                    displacement = disp.to_bytes((0, 1, 4)[mode], 'little', signed=True)
                    for group in (2, 4):
                        pc += 256
                        modrm = (mode << 6) | (group << 3) | 4
                        branch = prefix + bytes([0xff, modrm, sib]) + displacement
                        # RET / MOV RAX,RDX / RET
                        code = branch + bytes.fromhex('c3 4889d0 c3')
                        target = pc + len(branch) + 1
                        for route, address in ((b'C', target), (b'U', target+1),
                                               (b'F', target), (b'H', target+3)):
                            frame = bytearray(rng.randbytes(FRAME))
                            struct.pack_into('<Q', frame, 0, 0xad7)
                            start = (0x6100 if route == b'F' else 0x6000) - disp
                            # When both operands alias, use the first reachable
                            # address. Otherwise force 64-bit wrapping arithmetic.
                            idx = ((start + scale) // (scale + 1) if base == index
                                   else rng.getrandbits(64))
                            val = idx if base == index else (start - idx * scale) % (1 << 64)
                            struct.pack_into('<Q', frame, 8+8*REGS.index(base), val)
                            struct.pack_into('<Q', frame, 8+8*REGS.index(index), idx)
                            if route != b'F':
                                offset = (val + idx * scale - start) % (1 << 64)
                                struct.pack_into('<Q', frame, RAM_OFFSET + offset, address)
                            requests.extend(struct.pack('<BQ', len(code), pc) + frame + code)
                            if group == 2:
                                struct.pack_into('<Q', frame, RAM_OFFSET + 240, pc + len(branch))
                            if address == target:
                                frame[8:16] = frame[24:32]
                            expected = route + frame if route in (b'C', b'H') else route
                            cases.append((code, route, expected))
    output = subprocess.check_output(['./jit', '--stack'], input=requests, timeout=30)
    pos = 0
    for code, route, expected in cases:
        if output[pos:pos+len(expected)] != expected:
            raise RuntimeError(f'indirect table mismatch for {code.hex()} on {route!r}')
        pos += len(expected)
    if pos != len(output):
        raise RuntimeError('unexpected extra callback output')
    print(f'PASS: {len(cases)} indexed indirect call and jump cases')


def main():
    check_indirect_tables()
    check_epilogues()
    check_frame_pointer()
    check_locals()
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
