"""Exercise every valid completed prefix and every possible stop boundary."""
import random
import struct
import subprocess

from handoff import STACK_FRAME
from test_function_flags import reference

PC = 0xffffffff00009000
# Each invocation changes flags and a stack word before the potential exit.
# PUSH RAX / ADD RAX,7 / MOV R8,[RBX] / LEA RBX,[RBX+1] / POP RCX / RET
LOAD = bytes.fromhex('50 4883c007 4c8b03 488d5b01 59 c3')
# PUSH RAX / ADD RAX,7 / DEC RDX / JNZ +2 / JMP RSI / POP RCX / RET
BRANCH = bytes.fromhex('50 4883c007 48ffca 7502 ffe6 59 c3')


def request(code, limit, frame, chain=False):
    directory = b'\x00' if code is None else struct.pack('<BQB', 1, PC, len(code)) + code
    if chain and code is not None:
        second = code.replace(bytes.fromhex('4883c007'), bytes.fromhex('4883c009'))
        directory = b'\x02' + directory[1:] + struct.pack('<QB', PC+64, len(second)) + second
    return struct.pack('<QB', PC, limit) + directory + frame


def expected_frame(code, initial, done, chain):
    if not done:
        return b''
    frame = bytearray(initial)
    flags, a, _, d, b = struct.unpack_from('<5Q', frame)
    for _ in range(done):
        saved = a
        struct.pack_into('<Q', frame, STACK_FRAME-16, a)
        increment = 9 if chain and a & 8 else 7
        flags, a = reference('add', a, increment, 64, flags)
        if code == LOAD:
            start = STACK_FRAME - 256 + b - 0x6000
            frame[40:48] = frame[start:start+8]
            b += 1
        else:
            flags, d = reference('dec', d, 1, 64, flags)
        flags |= 0x200  # ADD and DEC preserve IF
        struct.pack_into('<5Q', frame, 0, flags, a, saved, d, b)
    return frame


def check(chain):
    mode = '--linked-chain' if chain else '--linked-batch'
    rng = random.Random(106)
    payload, cases = bytearray(), []
    for code, failure in ((LOAD, b'F'), (BRANCH, b'U')):
        for stop in range(64):
            for fail in (False, True):
                limit = 64 if fail else stop+1
                done = stop if fail else limit
                frame = bytearray(rng.randbytes(STACK_FRAME))
                # Cross carry and signed overflow, including on the failed call.
                a = (1 << (63 if stop & 1 else 64)) - 7 * stop - 1
                struct.pack_into('<5Q', frame, 0, 0xad7, a, 0, stop+1 if fail else 65,
                                 0x60f9-stop if fail else 0x6000)
                struct.pack_into('<Q', frame, 56, PC+256)
                cold = not fail and not stop
                payload += request(code if cold else None, limit, frame, chain)
                status = failure if fail else b'C' if cold else b'H'
                cases.append(status + bytes([done]) + expected_frame(code, frame, done, chain))
    if chain:
        # Publish only the first caller. RAX 1 becomes 8, selecting the
        # absent second PC, even though that PC was previously cached.
        struct.pack_into('<5Q', frame, 0, 0xad7, 1, 0, 65, 0x6000)
        payload += request(BRANCH, 64, frame)
        cases.append(b'U\x01' + expected_frame(BRANCH, frame, 1, chain))
        struct.pack_into('<Q', frame, 8, 8)
        payload += request(None, 64, frame)
        cases.append(b'U\x00')
        struct.pack_into('<Q', frame, 8, 1)
    # Rejected replacement must retire the previous directory even on reuse.
    payload += request(b'\xcc', 64, frame) + request(None, 64, frame)
    cases.extend([b'U\x00', b'U\x00'])
    reply = subprocess.check_output(['./jit', mode], input=payload, timeout=15)
    offset = 0
    for index, expected in enumerate(cases):
        actual = reply[offset:offset+len(expected)]
        if actual != expected:
            pos = next((i for i, (a, b) in enumerate(zip(actual, expected)) if a != b), len(actual))
            raise RuntimeError(f'batch {index}, byte {pos}, {actual[:2]!r} vs {expected[:2]!r}')
        offset += len(expected)
    if offset != len(reply):
        raise RuntimeError('trailing batch output')

    valid = request(LOAD, 64, frame, chain)
    bad = [valid[:n] for n in (1, 7, 8, 9, 10, 18, 19, 22, len(valid)-1)]
    bad.extend(request(LOAD, n, frame, chain) for n in (0, 65, 255))
    for i, data in enumerate(bad):
        proc = subprocess.run(['./jit', mode], input=data, stdout=subprocess.PIPE,
                              timeout=5)
        if proc.returncode != 2 or proc.stdout:
            raise RuntimeError(f'malformed batch {i} accepted')
    print(f'PASS: {len(cases)} {mode} replies, all 64 fault boundaries, {len(bad)} malformed inputs')


if __name__ == '__main__':
    check(False)
    check(True)
