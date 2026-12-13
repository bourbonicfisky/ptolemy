"""Cooperative bare-metal routine handoff. No installed disk or network."""
from contextlib import contextmanager
import hashlib
import mmap
import tempfile
import os
from pathlib import Path
import random
import select
import subprocess
import struct
import time

import frame_cases
import frame_delta
from bench import assemble, CASES, HERE, OUTPUT

FRAME = OUTPUT + 40  # RFLAGS, RSI, RDI and XMM3 in addition to benchmark state
RAM_OFFSET = FRAME - 256
STACK_FRAME = FRAME + 8  # RBP follows RDI in stack mode


def read_exact(pipe, size):
    data = bytearray()
    deadline = time.monotonic() + 10
    while len(data) < size:
        if not select.select([pipe], [], [], max(0, deadline - time.monotonic()))[0]:
            raise TimeoutError(f'guest sent {len(data)} of {size} bytes')
        part = pipe.read(size - len(data))
        if not part:
            raise EOFError('guest closed COM1')
        data.extend(part)
    return bytes(data)


def guest_args():
    return ['./qemu', '-L', os.environ['QEMU_DATA'], '-machine', 'q35,accel=tcg',
            '-cpu', 'core2duo', '-m', '64', '-smp', '1', '-nodefaults',
            '-display', 'none', '-nic', 'none', '-no-reboot', '-monitor', 'none',
            '-drive', 'if=ide,format=raw,file=swap.img,snapshot=on',
            '-device', 'isa-debug-exit,iobase=0xf4,iosize=1', '-serial', 'stdio']


@contextmanager
def guest_session(shared):
    args = guest_args()
    if not shared:
        with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as guest:
            yield guest, None
        return
    # The test runner changes to a disposable, non-boot directory first.
    # Limit the host mapping to the low 32 KiB containing both frames.
    with tempfile.NamedTemporaryFile(dir='.', prefix='steady-') as backing:
        backing.truncate(64 << 20)
        args[args.index('-machine')+1] += ',memory-backend=ram'
        args.extend(['-object', 'memory-backend-file,id=ram,size=64M,share=on,mem-path='
                     + Path(backing.name).name])
        with mmap.mmap(backing.fileno(), 32768) as ram, subprocess.Popen(
                args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as guest:
            yield guest, ram


def boot(calls, worker=None, directory=None, size=FRAME, segments=None, reuse=False,
         period=None, metrics=None, delta=False, batches=None, window=0, shared=False):
    if shared and (size != STACK_FRAME or batches is None or not reuse):
        raise ValueError("mapped frames require a resident stack batch")
    if window and (window < 1 or metrics is None or len(calls) % window or len(calls) < 2*window):
        raise ValueError('timing requires a complete warmup and whole sample windows')
    ram_offset = size - 256
    with guest_session(shared) as (guest, ram):
        try:
            if directory is not None:
                if read_exact(guest.stdout, len(directory)) != directory:
                    raise RuntimeError('resident code or directory mismatch')
                if worker is not None and worker.stdin.write(directory) != len(directory):
                    raise RuntimeError('incomplete resident registration')
            frames, routes = [], ''
            wire = len(directory or b'')
            baseline = 0
            published = registered = None
            code_bytes = 0
            previous = None
            compact = 0
            worker_ns = 0
            windows = []

            def read_frame(prior, refresh):
                if delta:
                    return frame_delta.receive(lambda n: read_exact(guest.stdout, n), prior, refresh)
                return read_exact(guest.stdout, size), size

            for turn, (pc, code) in enumerate(calls):
                if read_exact(guest.stdout, 1) != (b'M' if shared else b'H'):
                    raise RuntimeError('missing handshake')
                address = b''
                if pc is not None:
                    address = read_exact(guest.stdout, 8)
                    if address != struct.pack('<Q', pc):
                        raise RuntimeError(f'unexpected guest PC on call {turn}')
                done = 0
                returned = None
                if batches is not None:
                    limit = read_exact(guest.stdout, 1)[0]
                    if not 1 <= limit <= 64 or limit != batches[turn]:
                        raise RuntimeError(f'invalid batch size at turn {turn}')
                    address += bytes([limit])
                if shared:
                    state, entry_bytes = ram[0x5f70:0x5f70+size], 0
                else:
                    state, entry_bytes = read_frame(previous, turn % 64 == 0)
                sent = len(code) if directory is None else 0
                if reuse:
                    sent = read_exact(guest.stdout, 1)[0]
                    if sent and sent != len(code):
                        raise RuntimeError('invalid guest publication length')
                    if not sent and published != (pc, code):
                        raise RuntimeError('guest reused missing or stale code')
                    code_bytes += 1 + sent
                if sent:
                    if read_exact(guest.stdout, sent) != code:
                        raise RuntimeError('guest routine differs from assembled code')
                    published = (pc, code)
                response = b'Q'
                route = 'Q'
                # Deliberately run the second invocation in QEMU.
                if worker is not None and (batches is not None or (turn % period if period else turn) != 1):
                    request = address + state
                    if segments:
                        # The guest supplied and verified the entire image above.
                        records = b''.join(struct.pack('<QB', pc + start, stop - start)
                                           + code[start:stop] for start, stop in segments)
                        # A QEMU-only turn can change the published bytes
                        # without updating the worker's active directory.
                        if reuse and registered == records:
                            request = address + b'\x00' + state
                        else:
                            request = address + bytes([len(segments)]) + records + state
                            registered = records
                    elif directory is None:
                        request = bytes([len(code)]) + request + code
                    if window:
                        worker_start = time.perf_counter_ns()
                    if worker.stdin.write(request) != len(request):
                        raise RuntimeError('incomplete JIT request')
                    route = read_exact(worker.stdout, 1).decode()
                    if route not in 'CHUF':
                        raise RuntimeError('bad JIT status')
                    if batches is not None:
                        done = read_exact(worker.stdout, 1)[0]
                        if done > limit or (done == limit) != (route in 'CH'):
                            raise RuntimeError(f'invalid batch completion at turn {turn}')
                    if route in 'CH' or done:
                        returned = read_exact(worker.stdout, size)
                        if window:
                            worker_ns += time.perf_counter_ns() - worker_start
                        if shared:
                            # The guest waits in read_batch until both bytes arrive.
                            ram[0x5f70:0x5f70+size] = returned
                            response = b'N'
                        elif returned[ram_offset:] == state[ram_offset:]:
                            response = b'R' + returned[:ram_offset]
                        else:
                            response = b'N' + returned
                        if delta and not shared:
                            patch = b'D' + frame_delta.encode(state, returned)
                            if len(patch) < len(response):
                                response = patch
                                compact += 1
                    elif window:
                        worker_ns += time.perf_counter_ns() - worker_start
                command = bytes([done]) + response if batches is not None else response
                if batches is not None and metrics is not None:
                    metrics.setdefault('prefixes', []).append((done, returned))
                if guest.stdin.write(command) != len(command):
                    raise RuntimeError('incomplete command')
                if read_exact(guest.stdout, 1) != response[:1]:
                    raise RuntimeError('incorrect continuation')
                if shared:
                    result, result_bytes = ram[0x7000:0x7000+size], 0
                else:
                    result, result_bytes = read_frame(state, False)
                previous = result
                # Both directions on COM1, including the handshake, PC,
                # entry frame, reply, acknowledgement and continuation.
                common = 2 + len(address) + len(state) + len(result)
                wire += 2 + len(address) + entry_bytes + result_bytes + len(command) + sent + int(reuse)
                baseline += common + len(code) + 1 + (size if route in 'CH' else 0)
                frames.append((state, result))
                routes += route
                if window and (turn + 1) % window == 0:
                    # Exclude the first full window, including cold publication.
                    now = time.perf_counter_ns()
                    if turn + 1 > window:
                        windows.append((now - start_ns, worker_ns, wire - start_wire))
                    start_ns, start_wire, worker_ns = now, wire, 0
            if window:
                metrics['windows'] = windows
            if guest.wait(timeout=5) != 33:
                raise RuntimeError('guest did not finish')
            if metrics is not None:
                metrics.update(wire=wire, code=code_bytes, compact=compact)
            if reuse and worker is not None:
                full = sum(len(code) for _, code in calls)
                if code_bytes >= full:
                    raise RuntimeError('linked reuse failed to reduce code traffic')
                print(f'Linked COM1 code {code_bytes} bytes with length tags vs {full} original')
            if directory is not None and worker is not None:
                if wire >= baseline:
                    raise RuntimeError('resident trace did not reduce serial traffic')
                print(f'COM1 payload {wire} bytes vs {baseline} with full code and RAM')
            return frames, routes
        finally:
            if guest.poll() is None:
                guest.kill()


def compile_leaf(name):
    fold = name.startswith('fold')
    source = 'fold.c' if fold else 'mix.c'
    defines = ['-DFOLD_XOR'] if name == 'fold xor' else []
    # The fixture accepts only this known function shape. Fail clearly when
    # a toolchain update changes it instead of modifying the compiled bytes.
    expected = '48 89 d0 48 31 c8 4c 01 c0 48 ff c9 75 f5 c3'
    if fold:
        op = '33' if defines else '03'
        expected = f'48 89 d0 49 {op} 44 c8 f8 48 ff c9 75 f6 c3'
    return compile_text(source, defines, expected)


def compile_text(source, defines, expected, scalar_o2=False, optimized=False, frame_pointer=False):
    optimization = (['-O2', '-fno-unroll-loops', '-fno-vectorize', '-fno-slp-vectorize']
                    if scalar_o2 else ['-O2' if optimized else '-Oz'])
    subprocess.run(['clang', '-target', 'x86_64-apple-macos10.6', '-march=core2',
                    *optimization, '-ffreestanding',
                    '-fno-omit-frame-pointer' if frame_pointer else '-fomit-frame-pointer',
                    *defines, '-c', HERE / source, '-o', 'leaf.o'], check=True)
    text = subprocess.check_output(['otool', '-t', 'leaf.o'], text=True)
    code = bytes.fromhex(' '.join(line.split(None, 1)[1] for line in text.splitlines()[2:]))
    if (hashlib.sha256(code).digest() if optimized or frame_pointer else code) != bytes.fromhex(expected):
        raise RuntimeError(f'unexpected {source} code generation: {code.hex()}')
    if optimized and expected == OPTIMIZED['and']:
        # Resolve the single Mach-O SIGNED1 relocation in SHUFPD. Place
        # __literal16 immediately after the aligned end of __text.
        reloc = subprocess.check_output(['otool', '-rv', 'leaf.o'], text=True)
        literal = subprocess.check_output(['otool', '-s', '__TEXT', '__literal16', 'leaf.o'],
                                          text=True).splitlines()[2].split()
        if (reloc.splitlines()[-1].split() !=
                ['00000023', 'True', 'long', 'True', 'SIGNED1', 'False', 'LCPI0_0']
                or int(literal[0], 16) != 144 or len(literal) != 17):
            raise RuntimeError('unexpected AND literal or relocation')
        code = (code[:35] + struct.pack('<i', 144 - 40) + code[39:]).ljust(144, bytes(1))
        code += bytes.fromhex(''.join(literal[1:]))
    Path('loop.bin').write_bytes(code)
    return code


# Source expression and expected machine-code body, excluding the common
# MOV and DEC/JNZ/RET. Refuse unexpected compiler output before guest entry.
REDUCTIONS = {
    'sum': ('x+value', '480344f7f8'),
    'subtract': ('x-value', '482b44f7f8'),
    'xor': ('x^value', '483344f7f8'),
    'and': ('x&value', '482344f7f8'),
    'or': ('x|value', '480b44f7f8'),
    'min': ('x<value?x:value', '4889c1488b44f7f84839c1480f42c1'),
    'max': ('x>value?x:value', '4889c1488b44f7f84839c1480f47c1'),
    'product': ('x*value', '480faf44f7f8'),
    'zero-seeded sum': ('x+value', '480344f7f8'),
}


# Pin the raw Clang -O2 output before running it in the fixture.
OPTIMIZED = {
    'and': 'df9cc1654fe152abb513a09cf123642c8732220f6cf46d6811222facde3a4e3c',
    'sum': '04c17882bc1b279501021f79651f6b038079571e262246b96cd3fddf0db3dc81',
    'subtract': '8adb98c9f9ebe8293c4c25ad9dbe1c114f7c6833a64b216780f50d8559c8c7e5',
    'xor': '84acbff8843ce2f0297d5d275cb3e69f8caf506997a51b1a5c1cd83adb3fca4d',
    'or': 'fc6fc18f27c649291e0bcceade4d1bf41141a3bd9127dc2920b0b8c5c60d97f2',
    'min': '5a514f833c3e224b8157947e1ee7f4c01cfa345c031710476bc9e2a77d0b325e',
    'max': '0807618762e572a428fb623f071d75846ef6e6b277e5d0288988d056a5947745',
    'product': '3a9913ee2abcc50c1d1ec0f9cc2d8505125825299363677bb61f951067cf24e7',
    'zero-seeded sum': '36a47cc3195f69d79a7d575baf26bdf50179287f9717cb047a6cc97dc561e01c',
}


def compile_reduction(name, mode):
    expression, encoding = REDUCTIONS[name]
    defines = ['-DREDUCE=' + expression]
    first = '4889d0'
    if name == 'zero-seeded sum':
        defines.append('-DZERO_SEED')
        first = '31c0'
    if mode == "O2":
        return compile_text("reduce.c", defines, OPTIMIZED[name], optimized=True)
    scalar_o2 = mode == "scalar O2"
    if scalar_o2:
        first += '662e0f1f840000000000' + ('0f1f4000' if name == 'zero-seeded sum' else '0f1f00')
    back = 256 - len(bytes.fromhex(encoding)) - 5
    return compile_text('reduce.c', defines, first + encoding + f'48ffce75{back:02x}c3', scalar_o2)


def reduce_reference(name, x, values):
    mask = (1 << 64) - 1
    if name in ('swapped', 'swapped32'):
        width = 8 if name == 'swapped' else 4
        x = int.from_bytes(x.to_bytes(8, 'little')[:width], 'big')
        name = 'sum'
    elif name == 'rotated':
        x = ((x << 1) & mask) | (x >> 63)
        name = 'sum'
    if name == 'zero-seeded sum':
        x = 0
    for value in reversed(values):
        carry = 0
        if name in ('sum', 'zero-seeded sum'):
            carry = int(x + value > mask)
            x = (x + value) & mask
        elif name == 'subtract':
            carry = int(x < value)
            x = (x - value) & mask
        elif name == 'xor':
            x ^= value
        elif name == 'and':
            x &= value
        elif name == 'or':
            x |= value
        elif name in ('min', 'max'):
            carry = int(x < value)  # CMP before the conditional move
            x = min(x, value) if name == 'min' else max(x, value)
        elif name == 'product':
            sign = 1 << 63
            product = ((x ^ sign) - sign) * ((value ^ sign) - sign)
            carry = int(not -sign <= product < sign)
            x = product & mask
        else:
            raise ValueError(name)
    return x, carry


def check_lengths(name, code):
    # Direct worker calls stress all tail lengths, including the small
    # counts that bypass the main loop. Use odd factors to avoid zero products.
    rng = random.Random(106)
    requests = bytearray()
    expected = []
    for count in range(1, 34):
        seed = rng.getrandbits(64) | 1
        values = [rng.getrandbits(64) | int(name == 'product') for _ in range(32)]
        state = bytearray(FRAME)
        struct.pack_into('<Q', state, 0, 2)
        struct.pack_into('<Q', state, 24, seed)
        struct.pack_into('<QQ', state, 56, count, 0x6000)
        struct.pack_into('<32Q', state, RAM_OFFSET, *values)
        requests.extend(bytes([len(code)]) + state + code)
        expected.append((reduce_reference(name, seed, values[:count])[0], state[RAM_OFFSET:]))
    result = subprocess.run(['./jit', '--function'], input=requests, stdout=subprocess.PIPE,
                            check=True, timeout=5).stdout
    for index, (value, ram) in enumerate(expected[:-1]):
        start = index * (FRAME + 1)
        status = result[start:start+1]
        frame = result[start+1:start+1+FRAME]
        if (status != (b'H' if index else b'C') or frame[RAM_OFFSET:] != ram
                or struct.unpack_from('<Q', frame, 8)[0] != value):
            raise RuntimeError(f'{name}: incorrect native result for length {index+1}')
    if result[32*(FRAME+1):] != b'F':
        raise RuntimeError(f'{name}: expected bounds fault for length 33')


def check_reduction(name, frames, optimized, overrun=False):
    lengths = (32, 7, 33 if overrun else 31, 1) if optimized else (32,) * 4
    for turn, (initial, result) in enumerate(frames):
        check_result(name, initial, result, lengths[turn], optimized)


def check_result(name, initial, result, length, optimized):
    mask = (1 << 64) - 1
    x = struct.unpack_from('<Q', initial, 24)[0]
    count, pointer = struct.unpack_from('<QQ', initial, 56)
    if (count, pointer) != (length, 0x6000):
        raise RuntimeError('unexpected reduction arguments')
    values = struct.unpack_from('<32Q', initial, RAM_OFFSET)[:count]
    if count == 33:
        values += (123,)  # handoff.asm sentinel in QEMU RAM at 0x6100
    x, carry = reduce_reference(name, x, values)
    flags, rax = struct.unpack_from('<QQ', result)
    if rax != ((x << 7) & mask | x >> 57) or (not optimized and flags & 0x8d5 != 0x44 | carry):
        raise RuntimeError(f'{name}: incorrect return value or flags')
    if not optimized and struct.unpack_from('<QQ', result, 56) != (0, pointer):
        raise RuntimeError(f'{name}: incorrect final RSI or RDI')


def check_leaf(frames, name):
    mask = (1 << 64) - 1
    for initial, result in frames:
        _, _, count, x, _, step, _ = struct.unpack_from('<7Q', initial)
        if name.startswith('fold'):
            if count != 32 or step != 0x6000:
                raise RuntimeError('unexpected guest array')
            for value in reversed(struct.unpack_from('<32Q', initial, RAM_OFFSET)):
                total = x ^ value if name == 'fold xor' else x + value
                x = total & mask
        else:
            large = name.endswith('carry')
            if count != 37 or step != (0xf000000000000011 if large else 17):
                raise RuntimeError('unexpected guest arguments')
            for n in range(count, 0, -1):
                total = (x ^ n) + step
                x = total & mask
        flags, rax, rcx = struct.unpack_from('<3Q', result)
        # The QEMU continuation rotates the return value left by seven.
        if rax != ((x << 7) & mask | x >> 57) or rcx or (flags & 0x8d5) != (0x44 | (total >> 64)):
            raise RuntimeError('compiled leaf result or carry mismatch')


def exercise(name, code, options, expected, directory=None, segments=None):
    subprocess.run(['nasm', '-DHANDOFF', *options, '-I', str(HERE) + '/', '-f', 'bin',
                    HERE / 'guest.asm', '-o', 'swap.img'], check=True)
    with Path('swap.img').open('ab') as image:
        image.truncate(1024 * 1024)
    dispatch = '-DDISPATCH' in options
    calls = code if dispatch else [(None, code)] * 4
    mode = '--dispatch' if dispatch else '--function' if '-DOPTIMIZED' in options else '--handoff'
    if directory is not None:
        mode = '--resident'
    if '-DSTACK' in options:
        mode = '--linked' if segments else '--stack'
    size = STACK_FRAME if '-DSTACK' in options else FRAME
    reuse = '-DREUSE' in options
    if reuse:
        mode = '--linked-resident'
    control, _ = boot(calls, directory=directory, size=size, reuse=reuse)
    with subprocess.Popen(['./jit', mode], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, bufsize=0) as worker:
        try:
            resumed, routes = boot(calls, worker, directory, size, segments, reuse)
            worker.stdin.close()
            if worker.wait(timeout=5):
                raise RuntimeError('JIT worker failed')
        finally:
            if worker.poll() is None:
                worker.kill()
    if routes != expected or control != resumed:
        raise RuntimeError((name, routes, expected, 'state match', control == resumed))
    print(f'PASS: {name} {routes}, {len(calls)} QEMU continuations matched', flush=True)
    return resumed, routes


def exercise_dispatch(images):
    # The same PC may be rewritten. The same bytes may also run at two PCs.
    # Route expectations include hits following both eviction and fallback.
    # Change the seed with BSWAP RDX, BSWAP EDX and an unsupported ROL RDX,1.
    images = dict(images, swapped=bytes.fromhex('48 0f ca') + images['sum'],
                  swapped32=bytes.fromhex('0f ca') + images['sum'],
                  rotated=bytes.fromhex('48 d1 c2') + images['sum'])
    plan = [
        (0, 'sum', 32, 'C'),
        (1, 'xor', 7, 'Q'),
        (1, 'xor', 31, 'C'),
        (0, 'sum', 8, 'H'),
        (2, 'and', 24, 'C'),
        (3, 'product', 9, 'C'),
        (1, 'xor', 12, 'H'),
        (0, 'sum', 33, 'F'),
        (2, 'and', 13, 'H'),
        (0, 'sum', 16, 'H'),
        (4, 'sum', 17, 'C'),  # same bytes, new PC evicts product
        (1, 'xor', 32, 'H'),
        (3, 'product', 5, 'C'),
        (0, 'subtract', 31, 'C'),  # same PC and length, changed instructions
        (0, 'subtract', 2, 'H'),
        (0, 'sum', 11, 'C'),
        (4, 'sum', 4, 'H'),
        (1, 'min', 19, 'C'),
        (2, 'max', 20, 'C'),
        (3, 'or', 15, 'C'),
        (4, 'zero-seeded sum', 29, 'C'),
        (1, 'min', 6, 'H'),
        (2, 'max', 32, 'H'),
        (3, 'or', 3, 'H'),
        (4, 'zero-seeded sum', 1, 'H'),
        (4, 'swapped', 21, 'C'),
        (4, 'swapped32', 11, 'C'),
        (4, 'rotated', 17, 'U'),
        (3, 'or', 30, 'H'),
        (4, 'zero-seeded sum', 19, 'C'),
        (4, 'zero-seeded sum', 23, 'H'),
    ]
    offsets, data, rows, calls = {}, bytearray(), bytearray(), []
    for slot, name, count, _ in plan:
        pc = 0x9000 + slot * 256
        code = images[name]
        if name not in offsets:
            offsets[name] = len(data)
            data.extend(code)
        rows.extend(struct.pack('<QHBB', pc, offsets[name], len(code), count))
        calls.append((pc, code))
    Path('images.bin').write_bytes(data)
    Path('schedule.bin').write_bytes(rows)
    expected = ''.join(row[3] for row in plan)
    frames, routes = exercise('O2 mixed dispatch', calls, ['-DREDUCE', '-DDISPATCH'], expected)
    for (_, name, count, _), (initial, result) in zip(plan, frames):
        check_result(name, initial, result, count, True)
    return routes


def exercise_dynamic(images):
    # The guest receives a directory of four resident leaves, never a call list.
    # Predict the path independently to validate every PC before native entry.
    names = ('sum', 'xor', 'subtract', 'swapped')
    leaves = [images[name] for name in names[:3]] + [bytes.fromhex('48 0f ca') + images['sum']]
    Path('images.bin').write_bytes(b''.join(code.ljust(256, bytes(1)) for code in leaves))
    directory = bytes([len(leaves)]) + b''.join(
        struct.pack('<QB', 0x8200 + i * 256, len(code)) + code for i, code in enumerate(leaves))
    rounds = 32
    options = ['-DREDUCE', '-DDISPATCH', '-DDYNAMIC', f'-DROUNDS={rounds}']
    options += [f'-DLEN{i}={len(code)}' for i, code in enumerate(leaves)]
    history = ''
    paths = []
    for start in (0x163456789abcdef0, 0x143456789abcdef0):
        # Reconstruct the guest's initial data and the extra QEMU-only word.
        ram = bytearray(((RAM_OFFSET+i+1) ^ 0x5a) & 255 for i in range(256))
        seed = start
        calls, inputs, resident = [], [], set()
        expected = ''
        for turn in range(rounds):
            slot = seed & 3
            count = 33 if seed & 0x380 == 0x380 else 1 + ((seed >> 2) & 31)
            calls.append((0x8200 + slot * 256, leaves[slot]))
            inputs.append((names[slot], seed, count, bytes(ram)))
            if turn == 1:
                expected += 'Q'
            else:
                expected += 'F' if count == 33 else 'H' if slot in resident else 'C'
                resident.add(slot)
            values = struct.unpack('<32Q', ram) + (123,)
            raw, _ = reduce_reference(names[slot], seed, values[:count])
            seed = ((raw << 7) & ((1 << 64) - 1)) | (raw >> 57)
            struct.pack_into('<Q', ram, ((seed >> 10) & 31) * 8, raw)
        print(f'Resident registration {len(directory)} bytes replaces '
              f'{sum(len(code) for _, code in calls)} repeated code bytes')
        paths.append([pc for pc, _ in calls])
        if len(set(paths[-1])) != 4 or set(expected) != set('CQHF'):
            raise RuntimeError('dynamic path lost cache or fallback coverage')
        frames, routes = exercise(f'dynamic seed {start:#x}', calls,
                                  options + [f'-DSEED={start:#x}'], expected, directory)
        for turn, ((name, arg, count, data), (initial, result)) in enumerate(zip(inputs, frames)):
            if (struct.unpack_from('<Q', initial, 24)[0] != arg or
                    initial[RAM_OFFSET:] != data or result[RAM_OFFSET:] != data):
                raise RuntimeError(f'dynamic argument or RAM mismatch on call {turn}')
            check_result(name, initial, result, count, True)
        history += routes
    if paths[0][0] != paths[1][0] or paths[0][1] == paths[1][1]:
        raise RuntimeError('one-bit seed change did not redirect the second call')
    return history


def compile_caller(mode):
    # Only these pinned layouts have reviewed local branch relocations.
    optimized = mode == 'O2'
    mix, wrap = (32, 48) if optimized else (20, 28)
    text = bytes.fromhex('50 e800000000 4889c7 e800000000 4883c007 59 c3')
    if optimized:
        text += bytes.fromhex('662e0f1f840000000000 6690')
    text += bytes.fromhex('488d4711 480fc8 c3')
    if optimized:
        text += bytes.fromhex('0f1f840000000000')
    text += bytes.fromhex('50 e800000000 4883c003 59 c3')
    symbols = {'_caller': 0, '_mix': mix, '_wrap': wrap}
    sites = {2: '_wrap', 10: '_mix', wrap+2: '_mix'}
    return link_caller('caller.c', text, optimized, symbols, sites), wrap


def compile_locals(mode):
    text = bytes.fromhex('48 83 ec 18 48 89 7c 24 10 48 8d 47 05 48 89 44 24 08 '
                         'e8 00 00 00 00 48 89 04 24 48 8b 44 24 10 48 33 44 24 08 '
                         '48 03 04 24 48 83 c4 18 c3')
    if mode == 'O2':
        text += bytes.fromhex('66 90')
    symbols = {'_caller': 0, '_mix': len(text)}
    text += bytes.fromhex('48 8d 47 11 48 0f c8 c3')
    return link_caller('locals.c', text, mode == 'O2', symbols, {19: '_mix'})


def compile_byref(mode):
    if mode == 'Oz':
        text = bytes.fromhex('50 4883c705 4889e0 488938 4889c7 e800000000 4883c007 59 c3')
        site = 15
    else:
        text = bytes.fromhex('50 4883c705 48893c24 4889e7 e800000000 4883c007 59 c3 '
                             '660f1f840000000000')
        site = 13
    symbols = {'_caller': 0, '_combine': len(text)}
    text += bytes.fromhex('488b07 480fc8 c3')
    return link_caller('byref.c', text, mode == 'O2', symbols, {site: '_combine'}), site + 4


def compile_array_caller(mode):
    # Reuse the independently verified sum body from the leaf suite.
    text = bytes.fromhex('50 e800000000 480fc8 4883c007 59 c3')
    if mode == 'O2':
        text += b'\x90'
    symbols = {'_caller': 0, '_sum': len(text)}
    text += compile_reduction('sum', mode)
    return link_caller('array_caller.c', text, mode == 'O2', symbols, {2: '_sum'})


def link_caller(source, text, optimized, expected_symbols, sites, frame_pointer=False):
    expected = text if frame_pointer else (hashlib.sha256(text).hexdigest() if optimized else text.hex())
    code = bytearray(compile_text(source, [], expected, optimized=optimized, frame_pointer=frame_pointer))
    reloc = subprocess.check_output(['otool', '-rv', 'leaf.o'], text=True)
    symbols = subprocess.check_output(['nm', '-n', 'leaf.o'], text=True)
    offsets = {row[2]: int(row[0], 16) for row in map(str.split, symbols.splitlines())}
    if offsets != expected_symbols:
        raise RuntimeError('unexpected caller symbol table')
    for row in reloc.splitlines()[3:]:
        fields = row.split()
        site = int(fields[0], 16)
        if (fields[1:-1] != ['True', 'long', 'True', 'BRANCH', 'False'] or
                sites.pop(site, None) != fields[-1]):
            raise RuntimeError(f'unexpected caller relocation {row}')
        struct.pack_into('<i', code, site, offsets[fields[-1]] - site - 4)
    if sites:
        raise RuntimeError('missing local branch relocation')
    return bytes(code)


def exercise_replacement():
    # Only the callee changes at 0x9010. ROL is valid guest code outside
    # this decoder, so it must retire the cached BSWAP implementation.
    pc = 0x9000
    caller = bytes.fromhex('e8 0b000000 4883c007 c3')
    bodies = ('488d4711 480fc8 c3', '488d4717 480fc8 c3', '488d4717 48d1c0 c3')
    images = [caller.ljust(16, b'\x90') + bytes.fromhex(body) for body in bodies]
    order = (0, 1, 1, 1, 2, 1, 1, 0, 0)
    Path('images.bin').write_bytes(b''.join(images))
    Path('schedule.bin').write_bytes(b''.join(
        struct.pack('<QHBB', pc, i*24, 24, 1) for i in order))
    frames, routes = exercise('linked callee replacement', [(pc, images[i]) for i in order],
                              ['-DDISPATCH', '-DSTACK'], 'CQCHUCHCH',
                              segments=[(0, len(caller)), (16, 24)])
    resident, extra = exercise('resident callee replacement', [(pc, images[i]) for i in order],
                               ['-DDISPATCH', '-DSTACK', '-DREUSE'], 'CQCHUCHCH',
                               segments=[(0, len(caller)), (16, 24)])
    if resident != frames:
        raise RuntimeError('code reuse changed replacement results')
    routes += extra
    mask = (1 << 64) - 1
    for i, (initial, result) in zip(order, frames):
        arg = struct.unpack_from('<Q', initial, 64)[0]
        x = (arg + (17 if i == 0 else 23)) & mask
        x = ((x << 1) | (x >> 63)) if i == 2 else int.from_bytes(x.to_bytes(8, 'little'), 'big')
        x = (x + 7) & mask
        ram = bytearray(initial[-256:])
        struct.pack_into('<Q', ram, 240, pc+5)
        if result[-256:] != ram or struct.unpack_from('<Q', result, 8)[0] != ((x << 7) & mask | x >> 57):
            raise RuntimeError('stale callee result or return address')
    return routes


def exercise_callbacks():
    # Pinned Clang -O2 callers, with and without an RBP frame. Both targets
    # follow the caller at 16-byte boundaries. The third target is QEMU-only.
    prefixes = {
        'REGISTER': ('50 ffd6 4883c007 59 c3 0f1f8000000000',
                     '55 4889e5 ffd6 4883c007 5d c3 0f1f4000'),
        'POINTER_SLOT': ('50 ff16 4883c007 59 c3 0f1f8000000000',
                         '55 4889e5 ff16 4883c007 5d c3 0f1f4000'),
        'TABLE': ('50 ff14d6 4883c007 59 c3 660f1f440000',
                  '55 4889e5 ff14d6 4883c007 5d c3 0f1f00'),
        'TAIL_CALL': ('ffe6 662e0f1f840000000000 0f1f4000',
                      '55 4889e5 5d ffe6 660f1f840000000000'),
        'SPILL': ('50 48893424 488b0424 ffd0 4883c007 59 c3 662e0f1f840000000000 0f1f440000',
                  '55 4889e5 4883ec10 488975f8 488b45f8 ffd0 4883c007 4883c410 5d c3 0f1f4000'),
    }
    targets = ('488d4711 480fc8 c3 0f1f840000000000 488d4705 c3',
               '55 4889e5 488d4711 480fc8 5d c3 0f1f00 55 4889e5 488d4705 5d c3')
    history = ''
    pc = 0x9000
    for kind, variants in prefixes.items():
        for fp, prefix in enumerate(variants):
            first = len(bytes.fromhex(prefix))
            if kind == 'TABLE':
                sequence, expected = (0, 1, 1, 2, 32, 0), 'CQHUFH'
            else:
                sequence, expected = (first, first+16, first+16, 240, first), 'CQHUH'
            digest = hashlib.sha256(bytes.fromhex(prefix + ' ' + targets[fp])).hexdigest()
            code = compile_text('callback.c', ['-D' + kind], digest, optimized=True, frame_pointer=fp)
            Path('images.bin').write_bytes(code)
            Path('schedule.bin').write_bytes(b''.join(
                struct.pack('<QHBB', pc, 0, len(code), offset) for offset in sequence))
            options = ['-DDISPATCH', '-DSTACK', '-DCALLBACK']
            if kind in ('POINTER_SLOT', 'TABLE'):
                options.append('-D' + kind)
            label = f'callback {kind} RBP={fp}'
            # Split at the two Clang entry points, excluding alignment NOPs.
            caller_end = code.index(b'\xff\xe6') + 2 if kind == 'TAIL_CALL' else code.index(b'\xc3') + 1
            parts = [(0, caller_end), (first, first + (13 if fp else 8)), (first+16, len(code))]
            for prefix, segments, flags in (('', None, options), ('split ', parts, options),
                                            ('resident ', parts, options + ['-DREUSE'])):
                name = prefix + label
                frames, routes = exercise(name, [(pc, code)] * len(sequence), flags, expected,
                                          segments=segments)
                for offset, (initial, result) in zip(sequence, frames):
                    check_callback(kind, fp, pc, first, offset, initial, result)
                history += routes
    return history


def check_callback(kind, fp, pc, first, offset, initial, result):
    mask = (1 << 64) - 1
    rsi, arg, rbp = struct.unpack_from('<QQQ', initial, 56)
    ram = bytearray(initial[-256:])
    if kind == 'TABLE':
        entries = (first, first + 16, 240)
        if (rsi != 0x6000 or struct.unpack_from('<Q', initial, 24)[0] != offset or
                struct.unpack_from('<3Q', ram) != tuple(pc + i for i in entries)):
            raise RuntimeError('incorrect guest callback table or index')
        offset = first if offset == 32 else entries[offset]
    pointer = pc + offset
    if kind == 'POINTER_SLOT':
        if rsi != 0x6000 or struct.unpack_from('<Q', ram)[0] != pointer:
            raise RuntimeError('incorrect guest pointer slot')
    elif kind != 'TABLE' and rsi != pointer:
        raise RuntimeError('incorrect guest function pointer')
    if offset == first:
        answer = int.from_bytes(((arg + 17) & mask).to_bytes(8, 'little'), 'big')
    else:
        answer = (arg + (9 if offset == 240 else 5)) & mask
    if fp:
        struct.pack_into('<Q', ram, 240, rbp)
    if kind != 'TAIL_CALL':
        answer = (answer + 7) & mask
        if not fp:
            struct.pack_into('<Q', ram, 240, arg)
        if kind == 'SPILL':
            struct.pack_into('<Q', ram, 232 if fp else 240, pointer)
        slot = 216 if fp and kind == 'SPILL' else 232
        continuation = {'SPILL': (11, 18), 'TABLE': (4, 7)}.get(kind, (3, 6))
        struct.pack_into('<Q', ram, slot, pc + continuation[fp])
        if fp and offset != 240:
            struct.pack_into('<Q', ram, slot-8, 0x60f0)
    if (result[-256:] != ram or struct.unpack_from('<Q', result, 72)[0] != rbp or
            struct.unpack_from('<Q', result, 8)[0] != ((answer << 7) & mask | answer >> 57)):
        raise RuntimeError(f'callback {kind} RBP={fp}, target {pointer:#x} mismatch')


def exercise_stack():
    ram_offset = STACK_FRAME - 256

    def run(name, code, expected, counts=(1, 1, 1, 1), array=False, segments=None):
        pc = 0x9000
        Path('images.bin').write_bytes(code)
        Path('schedule.bin').write_bytes(b''.join(
            struct.pack('<QHBB', pc, 0, len(code), count) for count in counts))
        options = ['-DDISPATCH', '-DSTACK'] + (['-DREDUCE'] if array else [])
        return exercise(name, [(pc, code)] * 4, options, expected, segments=segments)

    mask = (1 << 64) - 1

    def mix(x):
        return int.from_bytes(((x + 17) & mask).to_bytes(8, 'little'), 'big')

    history = ''
    for mode in ('Oz', 'O2'):
        code, wrap = compile_caller(mode)
        frames, routes = run(f'{mode} nested calls', code, 'CQHH')
        mix_pc = 32 if mode == 'O2' else 20
        parts = [(0, 20), (mix_pc, mix_pc+8), (wrap, len(code))]
        split, extra = run(f'{mode} split nested calls', code, 'CQHH', segments=parts)
        if split != frames:
            raise RuntimeError('split nested call changed guest state')
        history += extra
        for initial, result in frames:
            arg = struct.unpack_from('<Q', initial, 64)[0]
            first = (mix(arg) + 3) & mask
            answer = (mix(first) + 7) & mask
            rax, rcx = struct.unpack_from('<QQ', result, 8)
            if rax != (((answer << 7) & mask) | answer >> 57) or rcx != arg:
                raise RuntimeError('nested return or register restore mismatch')
            # Both top-level calls reuse one slot. The nested slot survives.
            ram = bytearray(initial[ram_offset:])
            struct.pack_into('<4Q', ram, 216, 0x9000 + wrap + 6, arg, 0x9000 + 14, arg)
            if result[ram_offset:] != ram:
                raise RuntimeError('incorrect stack contents after return')
        history += routes

        frames, routes = run(f'{mode} stack locals', compile_locals(mode), 'CQHH')
        for initial, result in frames:
            arg = struct.unpack_from('<Q', initial, 64)[0]
            b = (arg + 5) & mask
            answer = ((arg ^ b) + mix(arg)) & mask
            ram = bytearray(initial[ram_offset:])
            struct.pack_into('<4Q', ram, 216, 0x9017, mix(arg), b, arg)
            if (result[ram_offset:] != ram or
                    struct.unpack_from('<Q', result, 8)[0] != ((answer << 7) & mask | answer >> 57)):
                raise RuntimeError('local spill, return PC or reload mismatch')
        history += routes

        code, continuation = compile_byref(mode)
        frames, routes = run(f'{mode} local by reference', code, 'CQHH')
        for initial, result in frames:
            arg = struct.unpack_from('<Q', initial, 64)[0]
            saved = (arg + 5) & mask
            answer = (int.from_bytes(saved.to_bytes(8, 'little'), 'big') + 7) & mask
            ram = bytearray(initial[ram_offset:])
            struct.pack_into('<QQ', ram, 232, 0x9000 + continuation, saved)
            if (result[ram_offset:] != ram or struct.unpack_from('<Q', result, 64)[0] != 0x60f0
                    or struct.unpack_from('<QQ', result, 8) !=
                    (((answer << 7) & mask | answer >> 57), saved)):
                raise RuntimeError('stack pointer, saved local or callee load mismatch')
        history += routes

        counts = (16, 4, 13, 1)
        frames, routes = run(f'{mode} array caller', compile_array_caller(mode),
                             'CQHH', counts, array=True)
        for count, (initial, result) in zip(counts, frames):
            seed = struct.unpack_from('<Q', initial, 24)[0]
            total = (seed + sum(struct.unpack_from('<16Q', initial, ram_offset)[:count])) & mask
            answer = (int.from_bytes(total.to_bytes(8, 'little'), 'big') + 7) & mask
            saved = struct.unpack_from('<Q', initial, 8)[0]
            ram = bytearray(initial[ram_offset:])
            struct.pack_into('<QQ', ram, 232, 0x9006, saved)
            if (struct.unpack_from('<QQ', initial, 56) != (count, 0x6000)
                    or result[ram_offset:] != ram
                    or struct.unpack_from('<QQ', result, 8) !=
                    (((answer << 7) & mask | answer >> 57), saved)):
                raise RuntimeError('array caller state mismatch')
        history += routes

    code = compile_text('redzone.c', [], '897c24fc83c705897c24f88b4424fc334424f8c3')
    frames, routes = run('32-bit red zone', code, 'CQHH')
    for initial, result in frames:
        a = struct.unpack_from('<I', initial, 64)[0]
        b = (a + 5) & 0xffffffff
        ram = bytearray(initial[ram_offset:])
        struct.pack_into('<II', ram, 240, b, a)
        if result[ram_offset:] != ram or struct.unpack_from('<Q', result, 8)[0] != (a ^ b) << 7:
            raise RuntimeError('32-bit red zone mismatch')
    history += routes

    for (name, mode), (digest, symbols, sites) in frame_cases.CASES.items():
        code = link_caller(name + '.c', digest, mode == 'O2', {'_caller': 0, **symbols},
                           sites.copy(), frame_pointer=True)
        counts = (16, 4, 13, 1)
        frames, routes = run(f'{mode} RBP {name}', code, 'CQHH', counts, name == 'array_caller')
        for count, (initial, result) in zip(counts, frames):
            frame_cases.check(name, mode, initial, result, count)
        history += routes

    # Preserve the flags from ADD across both common frame teardown forms.
    for label, prologue, epilogue in [('LEAVE', '55 4889e5', 'c9'),
                                      ('MOV and POP', '55 488bec', '4889ec 5d')]:
        code = bytes.fromhex(prologue + ' 4883ec20 48897df8 488b45f8 4883c007 ' + epilogue + ' c3')
        frames, routes = run(label, code, 'CQHH')
        for initial, result in frames:
            arg, saved = struct.unpack_from('<QQ', initial, 64)
            answer = (arg + 7) & mask
            ram = bytearray(initial[ram_offset:])
            struct.pack_into('<QQ', ram, 232, arg, saved)
            if (result[ram_offset:] != ram or result[72:80] != initial[72:80] or
                    struct.unpack_from('<Q', result, 8)[0] != ((answer << 7) & mask | answer >> 57)):
                raise RuntimeError(f'{label} frame restoration failed')
        history += routes

    # DEC RCX / JZ done / CALL self / ADD RAX,1 / done: RET.
    # The failed recursion must leave the cached image reusable.
    recursive = bytes.fromhex('48 ff c9 74 09 e8 f6 ff ff ff 48 83 c0 01 c3')
    counts = (16, 1, 17, 5)
    frames, routes = run('recursive recovery', recursive, 'CQFH', counts)
    for count, (initial, result) in zip(counts, frames):
        arg, depth = struct.unpack_from('<QQ', initial, 8)
        value = (arg + count - 1) & mask
        rax, rcx = struct.unpack_from('<QQ', result, 8)
        ram = bytearray(initial[ram_offset:])
        ram[248-8*(count-1):248] = struct.pack('<Q', 0x900a) * (count-1)
        if (depth != count or rcx or rax != ((value << 7) & mask | value >> 57)
                or result[ram_offset:] != ram):
            raise RuntimeError('recursive result or saved PC mismatch')
    history += routes

    # The sixteenth push is in valid QEMU RAM just below the native window.
    for depth, expected in ((15, 'CQHH'), (16, 'FQFF')):
        _, routes = run(f'stack depth {depth}', b'\x50'*depth + b'\x59'*depth + b'\xc3', expected)
        history += routes
    return history


def main():
    programs = [(key, body, "CQHH") for key, body in CASES.items()]
    programs += [
        ('fold sum', None, 'CQHH'),
        ('fold xor', None, 'CQHH'),
        ('Clang mix', None, 'CQHH'),
        ('Clang mix carry', None, 'CQHH'),
        ('linked', ['cmp rax, rbx', 'jb short low', 'add rax, rdx', 'jmp short start',
                    'low: sub rax, rdx', 'start: mov [rbx+3], rax', 'xor rax, rcx'], 'CQHH'),
        ('unsupported', ['rol rax, 1'], 'UQUU'),
        ('outside RAM', ['mov [rbx+2], rax', 'mov rax, [rbx+256]'], 'FQFF'),
        ('late fault', ['add rbx, r8', 'jmp short start', 'start: mov [rbx], rax',
                        'mov rax, [rbx+190]'], 'CQHF'),
    ]
    history = ''
    for name, body, expected in programs:
        options = []
        if body is None:
            code = compile_leaf(name)
            if name.startswith('fold'):
                options.append('-DFOLD')
            options.append('-DLEAF')
            if name.endswith('carry'):
                options.append('-DLARGE_STEP')
        else:
            code = assemble(body, linked=name in ('linked', 'late fault'))
        resumed, routes = exercise(name, code, options, expected)
        if body is None:
            check_leaf(resumed, name)
        history += routes

    images = {}
    for mode in ('O2', 'Oz', 'scalar O2'):
        optimized = mode == 'O2'
        options = ['-DLEAF', '-DREDUCE'] + (['-DOPTIMIZED'] if optimized else [])
        for name in (OPTIMIZED if optimized else REDUCTIONS):
            code = compile_reduction(name, mode)
            if optimized:
                images[name] = code
                check_lengths(name, code)
            frames, routes = exercise(f'{mode} {name}', code, options, 'CQHH')
            check_reduction(name, frames, optimized)
            history += routes

    history += exercise_dispatch(images)
    history += exercise_dynamic(images)
    history += exercise_stack()
    history += exercise_callbacks()
    history += exercise_replacement()

    # Reuse a compiled vector function after a cached load crossed the window.
    code = compile_reduction('sum', 'O2')
    frames, routes = exercise('O2 vector recovery', code,
                              ['-DLEAF', '-DREDUCE', '-DOPTIMIZED', '-DOVERRUN'], 'CQFH')
    check_reduction('sum', frames, True, overrun=True)
    history += routes

    print(f'PASS: {32*len(OPTIMIZED)} optimized results against Python, {len(OPTIMIZED)} bounds faults')
    print(f'PASS: {len(history)} continuations, {history.count("C")} compiled, '
          f'{history.count("H")} cached, {history.count("Q")} controls, '
          f'{history.count("F") + history.count("U")} fallbacks')


if __name__ == '__main__':
    main()
