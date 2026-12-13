"""Compare addressed JIT requests with a four-entry Python LRU model."""
from collections import Counter, OrderedDict
import os
import random
import struct
import subprocess

from handoff import FRAME, STACK_FRAME, read_exact
from test_function_flags import reference


def check_resident():
    def image(pc, code):
        return struct.pack('<QB', pc, len(code)) + code

    def request(pc):
        return struct.pack('<Q', pc) + bytes(FRAME)

    # Adjacent functions, a gap and the highest possible address. An
    # unknown PC must consume its entire frame and leave existing hits intact.
    first = image(0x8000, b'\x90\xc3')
    last = image((1 << 64)-1, b'\xc3')
    table = b'\x03' + first + image(0x8002, b'\xc3') + last
    pcs = [0x8000, 0x8001, 0x8002, 0x8003, (1 << 64)-1, 0x8000]
    payload = table + b''.join(request(pc) for pc in pcs)
    output = subprocess.check_output(['./jit', '--resident'], input=payload, timeout=5)
    expected = b''.join(bytes([route]) + (b'' if route == ord('U') else bytes(FRAME))
                        for route in b'CUCUCH')
    if output != expected:
        raise RuntimeError('resident lookup, isolation or resynchronization failed')

    bad = [
        b'', b'\x00', b'\x05', b'\x01' + first[:-1],
        b'\x01' + image(0, b''), b'\x01' + image(0, bytes(193)),
        b'\x02' + first + first,
        b'\x02' + first + image(0x8001, b'\xc3'),
        b'\x02' + image(0x8001, b'\xc3') + first,
        b'\x01' + image((1 << 64)-1, b'\x90\xc3'),
        table + bytes(7), table + request(0x8000)[:-1],
    ]
    for index, payload in enumerate(bad):
        result = subprocess.run(['./jit', '--resident'], input=payload, stdout=subprocess.PIPE,
                                timeout=5)
        if result.returncode != 2 or result.stdout:
            raise RuntimeError(f'resident input {index} was not rejected cleanly')
    print(f'PASS: {len(pcs)} resident lookups and {len(bad)} malformed inputs')


def check_linked():
    def image(pc, code):
        return struct.pack('<QB', pc, len(code)) + code

    def request(pc, entries, state):
        return struct.pack('<QB', pc, len(entries)) + b''.join(entries) + state

    base = 0xffffffff00009000
    frame = bytearray(STACK_FRAME)
    struct.pack_into('<Q', frame, 0, 0xad7)
    data, expected = bytearray(), bytearray()
    # Both signed rel32 limits, adjacent images, and a backward call.
    for disp in (1, -6, -(1 << 31), (1 << 31)-1):
        callee = base + 5 + disp
        caller = image(base, b'\xe8' + struct.pack('<i', disp) + b'\xc3')
        target = image(callee, b'\xc3')
        result = frame.copy()
        struct.pack_into('<Q', result, STACK_FRAME-16, base+5)
        for route, entries in ((b'C', [caller, target]), (b'U', [caller]),
                               (b'H', [target, caller])):
            data += request(base, entries, frame)
            expected += route if route == b'U' else route + result

    # Zero count means reuse only in the opt-in resident worker. A
    # rejected directory clears all visibility, including unchanged slots.
    full = [caller, target]
    unsupported = image(callee, b'\xcc')
    plan = [
        (base, [], b'U'), (base, full, b'C'+result),
        (callee, [], b'H'+frame), (base+1, [], b'U'), (base, [], b'H'+result),
        (base, [caller], b'U'), (callee, [], b'U'), (base, [], b'U'),
        (base, full, b'H'+result), (base, [caller, unsupported], b'U'),
        (base, [], b'U'), (callee, [], b'U'), (base, full, b'C'+result),
        (base, [], b'H'+result),
    ]
    payload = b''.join(request(pc, entries, frame) for pc, entries, _ in plan)
    replies = subprocess.check_output(['./jit', '--linked-resident'], input=payload, timeout=5)
    if replies != b''.join(reply for _, _, reply in plan):
        raise RuntimeError('resident linked lookup, replacement or recovery mismatch')
    print(f'PASS: {len(plan)} resident linked requests')

    # Exercise every resume site in a nearly full return dispatcher.
    # RAX points at the RET in the currently executing image.
    pcs = [base + 256*(i+1) for i in range(4)]
    dense = b'\xff\xd0' * 95 + b'\x90\xc3'
    entries = [image(pc, dense) for pc in pcs]
    for i, pc in enumerate(pcs):
        struct.pack_into('<Q', frame, 8, pc+191)
        data += request(pc, entries, frame)
        struct.pack_into('<Q', frame, STACK_FRAME-16, pc+190)
        expected += (b'H' if i else b'C') + frame
    output = subprocess.check_output(['./jit', '--linked'], input=data, timeout=5)
    if output != expected:
        raise RuntimeError('linked call displacement, visibility or dense return mismatch')

    valid = request(base, [caller, target], frame)
    bad = [valid[:n] for n in (1, 7, 8, 9, 16, 17, 22, 23, 32, len(valid)-1)]
    bad += [request(base, items, frame) for items in
            ([], [target]*5, [caller, caller], [caller, image(base+5, b'\xc3')],
             [image((1 << 64)-1, b'\x90\xc3')])]
    for index, payload in enumerate(bad):
        result = subprocess.run(['./jit', '--linked'], input=payload, stdout=subprocess.PIPE,
                                timeout=5)
        if result.returncode != 2 or result.stdout:
            raise RuntimeError(f'linked input {index} was not rejected cleanly')
    print(f'PASS: linked rel32 boundaries, 380 return sites and {len(bad)} malformed requests')


def resident_cases(count):
    # Compare the resident worker with a guest model across changing subsets
    # of six possible callees. The low 32 bits of each target are identical.
    rng = random.Random(106)
    pc = 0xffffffff00009000
    pool = [(i << 32) + 0x9100 for i in range(6)]
    caller = struct.pack('<QB', pc, 3) + bytes.fromhex('ffd6 c3')
    active = {}
    mask = (1 << 64) - 1
    for turn in range(count):
        replace = turn == 0 or rng.randrange(4) == 0
        records = b'\x00'
        if replace:
            active = {addr: (rng.randrange(-128, 128) if rng.randrange(8) else 0)
                      for addr in rng.sample(pool, rng.randint(1, 3))}
            entries = [caller]
            for addr, value in active.items():
                # LEA RAX,[RDI+disp8] / RET, or a load from invalid RBX.
                code = (bytes.fromhex('488b03 c3') if value == 0 else
                        bytes.fromhex('488d47') + bytes([value & 255, 0xc3]))
                entries.append(struct.pack('<QB', addr, len(code)) + code)
            if rng.randrange(8) == 0:
                entries[-1] = entries[-1][:8] + b'\x01\xcc'
                active = {}
            rng.shuffle(entries)
            records = bytes([len(entries)]) + b''.join(entries)
        target = rng.choice(list(active) if active and rng.randrange(3) else pool)
        arg = rng.getrandbits(64)
        frame = bytearray(rng.randbytes(STACK_FRAME))
        struct.pack_into('<Q', frame, 0, 0xad7)
        struct.pack_into('<Q', frame, 32, 0)
        struct.pack_into('<QQ', frame, 56, target, arg)
        request = struct.pack('<Q', pc) + records + frame
        if target not in active:
            yield request, b'U', b''
        elif not active[target]:
            yield request, b'F', b''
        else:
            struct.pack_into('<Q', frame, 8, (arg + active[target]) & mask)
            struct.pack_into('<Q', frame, STACK_FRAME-16, pc+2)
            yield request, b'CH' if replace else b'H', frame


def check_resident_changes():
    # Stream through one process to bound memory while retaining its cache.
    count = int(os.environ.get('PT_JIT_REQUESTS', '2048'))
    if not 1 <= count <= 1000000:
        raise ValueError('PT_JIT_REQUESTS must be 1..1000000')
    totals = Counter()
    with subprocess.Popen(['./jit', '--linked-resident'], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, bufsize=0) as worker:
        try:
            for turn, (request, routes, expected) in enumerate(resident_cases(count)):
                if worker.stdin.write(request) != len(request):
                    raise RuntimeError(f'incomplete resident request at turn {turn}')
                route = read_exact(worker.stdout, 1)
                if route not in routes or read_exact(worker.stdout, len(expected)) != expected:
                    raise RuntimeError(f'resident directory mismatch at turn {turn}')
                totals[route] += 1
            worker.stdin.close()
            if worker.wait(timeout=5) or worker.stdout.read(1):
                raise RuntimeError('resident worker failed or sent extra data')
        finally:
            if worker.poll() is None:
                worker.kill()
    print(f'PASS: {count} modeled resident requests, {totals[b"C"]} compiled, '
          f'{totals[b"H"]} hits, {totals[b"F"]} faults, {totals[b"U"]} rejections')


def main():
    check_resident_changes()
    check_linked()
    check_resident()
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
