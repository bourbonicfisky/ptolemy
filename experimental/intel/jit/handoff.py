"""Cooperative bare-metal routine handoff. No installed disk or network."""
import os
from pathlib import Path
import select
import subprocess
import struct
import time

from bench import assemble, CASES, HERE, OUTPUT

FRAME = OUTPUT + 24  # RFLAGS, RSI and RDI in addition to benchmark state
RAM_OFFSET = FRAME - 256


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


def boot(code, worker=None):
    args = ['./qemu', '-L', os.environ['QEMU_DATA'], '-machine', 'q35,accel=tcg',
            '-cpu', 'core2duo', '-m', '64', '-smp', '1', '-nodefaults',
            '-display', 'none', '-nic', 'none', '-no-reboot', '-monitor', 'none',
            '-drive', 'if=ide,format=raw,file=swap.img,snapshot=on',
            '-device', 'isa-debug-exit,iobase=0xf4,iosize=1', '-serial', 'stdio']
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as guest:
        try:
            frames, routes = [], ''
            for turn in range(4):
                if read_exact(guest.stdout, 1) != b'H':
                    raise RuntimeError('missing handshake')
                state = read_exact(guest.stdout, FRAME)
                if read_exact(guest.stdout, len(code)) != code:
                    raise RuntimeError('guest routine differs from assembled code')
                response = b'Q'
                route = 'Q'
                # Deliberately run the second invocation in QEMU.
                if worker is not None and turn != 1:
                    request = bytes([len(code)]) + state + code
                    if worker.stdin.write(request) != len(request):
                        raise RuntimeError('incomplete JIT request')
                    route = read_exact(worker.stdout, 1).decode()
                    if route in ('C', 'H'):
                        response = b'N' + read_exact(worker.stdout, FRAME)
                    elif route not in ('U', 'F'):
                        raise RuntimeError('bad JIT status')
                if guest.stdin.write(response) != len(response):
                    raise RuntimeError('incomplete command')
                if read_exact(guest.stdout, 1) != response[:1]:
                    raise RuntimeError('incorrect continuation')
                result = read_exact(guest.stdout, FRAME)
                frames.append((state, result))
                routes += route
            if guest.wait(timeout=5) != 33:
                raise RuntimeError('guest did not finish')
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


def compile_text(source, defines, expected, scalar_o2=False):
    optimization = (['-O2', '-fno-unroll-loops', '-fno-vectorize', '-fno-slp-vectorize']
                    if scalar_o2 else ['-Oz'])
    subprocess.run(['clang', '-target', 'x86_64-apple-macos10.6', '-march=core2',
                    *optimization, '-ffreestanding', '-fomit-frame-pointer',
                    *defines, '-c', HERE / source, '-o', 'leaf.o'], check=True)
    text = subprocess.check_output(['otool', '-t', 'leaf.o'], text=True)
    code = bytes.fromhex(' '.join(line.split(None, 1)[1] for line in text.splitlines()[2:]))
    if code != bytes.fromhex(expected):
        raise RuntimeError(f'unexpected {source} code generation: {code.hex()}')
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


def compile_reduction(name, scalar_o2):
    expression, encoding = REDUCTIONS[name]
    defines = ['-DREDUCE=' + expression]
    first = '4889d0'
    if name == 'zero-seeded sum':
        defines.append('-DZERO_SEED')
        first = '31c0'
    if scalar_o2:
        first += '662e0f1f840000000000' + ('0f1f4000' if name == 'zero-seeded sum' else '0f1f00')
    back = 256 - len(bytes.fromhex(encoding)) - 5
    return compile_text('reduce.c', defines, first + encoding + f'48ffce75{back:02x}c3', scalar_o2)


def check_reduction(name, frames):
    mask = (1 << 64) - 1
    for initial, result in frames:
        x = struct.unpack_from('<Q', initial, 24)[0]
        count, pointer = struct.unpack_from('<QQ', initial, 56)
        if (count, pointer) != (32, 0x6000):
            raise RuntimeError('unexpected reduction arguments')
        if name == 'zero-seeded sum':
            x = 0
        for value in reversed(struct.unpack_from('<32Q', initial, RAM_OFFSET)):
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
        flags, rax = struct.unpack_from('<QQ', result)
        if rax != ((x << 7) & mask | x >> 57) or flags & 0x8d5 != 0x44 | carry:
            raise RuntimeError(f'{name}: incorrect return value or flags')
        if struct.unpack_from('<QQ', result, 56) != (0, pointer):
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


def exercise(name, code, options, expected):
    subprocess.run(['nasm', '-DHANDOFF', *options, '-I', str(HERE) + '/', '-f', 'bin',
                    HERE / 'guest.asm', '-o', 'swap.img'], check=True)
    with Path('swap.img').open('ab') as image:
        image.truncate(1024 * 1024)
    control, _ = boot(code)
    with subprocess.Popen(['./jit', '--handoff'], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, bufsize=0) as worker:
        try:
            resumed, routes = boot(code, worker)
            worker.stdin.close()
            if worker.wait(timeout=5):
                raise RuntimeError('JIT worker failed')
        finally:
            if worker.poll() is None:
                worker.kill()
    if routes != expected or control != resumed:
        raise RuntimeError((name, routes, expected, 'state match', control == resumed))
    print(f'PASS: {name} {routes}, four QEMU continuations matched', flush=True)
    return resumed, routes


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

    for mode in ('Oz', 'scalar O2'):
        for name in REDUCTIONS:
            code = compile_reduction(name, mode == 'scalar O2')
            frames, routes = exercise(f'{mode} {name}', code, ['-DLEAF', '-DREDUCE'], 'CQHH')
            check_reduction(name, frames)
            history += routes

    print(f'PASS: {len(history)} continuations, {history.count("C")} compiled, '
          f'{history.count("H")} cached, {history.count("Q")} controls, '
          f'{history.count("F") + history.count("U")} fallbacks')


if __name__ == '__main__':
    main()
