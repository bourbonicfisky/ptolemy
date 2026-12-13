"""Compare addressed JIT requests with a four-entry Python LRU model."""
from collections import Counter, OrderedDict
import random
import struct
import subprocess

from handoff import FRAME
from test_function_flags import reference


def main():
    rng = random.Random(106)
    # Address pairs differ only in their high bits. The final leaf ends at
    # UINT64_MAX, exercising the inclusive last byte without wrapping.
    pcs = [hi | lo for hi in (0, 0xffffffff00000000)
           for lo in (0x9000, 0x9100, 0x9200)] + [(1 << 64) - 5]
    resident = OrderedDict()
    images = dict.fromkeys(pcs, 1)
    requests, replies = bytearray(), []
    for turn in range(4096):
        pc = rng.choice(pcs)
        if rng.randrange(5) == 0:
            images[pc] = rng.randrange(-128, 128)
        imm = images[pc]
        flags, a = 2 | rng.getrandbits(1), rng.getrandbits(64)
        tail = bytes([turn & 255]) * (FRAME - 16)
        state = struct.pack('<QQ', flags, a) + tail
        previous = resident.pop(pc, None)
        if rng.randrange(16) == 0:
            code = b'\xcc\xc3'  # unsupported replacement retires this PC
            response = b'U'
        else:
            code = bytes.fromhex('48 83 c0') + bytes([imm & 255, 0xc3])
            route = b'H' if previous == code else b'C'
            resident[pc] = code
            if len(resident) > 4:
                resident.popitem(last=False)
            result = reference('add', a, imm, 64, flags)
            response = route + struct.pack('<QQ', *result) + tail
        requests.extend(struct.pack('<BQ', len(code), pc) + state + code)
        replies.append((pc, response))

    output = subprocess.check_output(['./jit', '--dispatch'], input=requests, timeout=15)
    offset = 0
    for turn, (pc, expected) in enumerate(replies):
        if output[offset:offset+len(expected)] != expected:
            raise RuntimeError(f'dispatch mismatch at turn {turn}, PC {pc:#x}')
        offset += len(expected)
    if offset != len(output):
        raise RuntimeError('unexpected extra worker output')
    counts = Counter(reply[:1] for _, reply in replies)
    print(f"PASS: {len(replies)} modeled dispatches, {counts[b'C']} compiled, "
          f"{counts[b'H']} hits, {counts[b'U']} rejections")


if __name__ == '__main__':
    main()
