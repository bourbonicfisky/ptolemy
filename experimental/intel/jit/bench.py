"""Compare the same bounded x86 loop under ARM64 translation and QEMU TCG."""
import os
from pathlib import Path
import random
import select
import statistics
import struct
import subprocess
import time

HERE = Path(__file__).resolve().parent
MASK = (1 << 64) - 1
REGS = ['rax', 'rcx', 'rdx', 'rbx', 'r8', 'r9']
LOW = ['eax', 'ecx', 'edx', 'ebx', 'r8d', 'r9d']
SEED = [MASK, 1, 0x123456789abcdef0, 0x8000000000000001, 17, 0xffffffff]
XMM = bytes(range(16)) + bytes.fromhex('8f007f40500f0e0d0102030405060708') + bytes(range(240, 256))


def pack(regs):
    return struct.pack('<6Q', *regs) + XMM


RAM = bytes(range(256))
OUTPUT = 96 + len(RAM)
CASES = {
    'indexed': ['mov rdx, rcx', 'and edx, r9d', 'mov rax, [rbx+rdx*8]',
                'add rax, r8', 'mov [rbx+rdx*8], rax'],
    'memory': ['mov rdx, [rbx+1]', 'add rdx, rcx', 'mov [rbx+1], rdx',
               'mov r9d, [rbx+r8*4]', 'xor r9d, edx', 'mov [rbx+r8*4], r9d'],
    'packed': ['paddd xmm0, xmm2', 'pshufb xmm0, xmm1', 'pxor xmm2, xmm0'] * 3,
    'branch': ['test rcx, r8', 'jz short skip', 'add rax, rdx', 'skip:',
               'cmp rax, rbx', 'jb short done', 'xor rax, rbx', 'done:'],
    'dependent': ['add rax, rbx', 'xor rax, rdx', 'sub rax, r8', 'add rax, rcx'] * 3,
    'parallel': ['add rax, rdx', 'sub rbx, r9', 'xor r8, rcx'] * 4,
    'mixed': ['mov r9d, eax', 'add rax, r8', 'or r9, rbx', 'xor edx, r9d',
              'sub r8d, ecx', 'and rbx, rax', 'add rdx, rbx', 'xor rax, rdx'] * 2,
}


def assemble(body, linked=False):
    if not linked:
        body = ['start:', *body]
    Path('loop.asm').write_text('\n'.join(['bits 64', *body, 'sub rcx, 1', 'jnz start']))
    subprocess.run(['nasm', '-f', 'bin', 'loop.asm', '-o', 'loop.bin'], check=True)
    return Path('loop.bin').read_bytes()


def native(state, code):
    result = subprocess.run(['./jit'], input=state + code, stdout=subprocess.PIPE,
                            timeout=15, check=True).stdout
    return result[-OUTPUT:], list(map(int, result[:-OUTPUT].splitlines()))


oracle_runs = 0


def oracle(state, **options):
    global oracle_runs
    Path('initial.bin').write_bytes(state)
    subprocess.run(['nasm', '-f', 'bin', HERE / 'guest.asm', '-o', 'boot.img'], check=True)
    with open('boot.img', 'ab') as image:
        image.truncate(1024 * 1024)
    oracle_runs += 1
    return debug_samples(OUTPUT, **options)


def debug_samples(size, *, qemu="./qemu", cpu="core2duo", stderr=None, trace_pc=None):
    args = [qemu, '-L', os.environ['QEMU_DATA'], '-machine', 'q35,accel=tcg',
            '-cpu', cpu, '-m', '64', '-smp', '1', '-nodefaults',
            '-display', 'none', '-nic', 'none', '-no-reboot',
            '-drive', 'if=ide,format=raw,file=boot.img,readonly=off,snapshot=on',
            '-device', 'isa-debug-exit,iobase=0xf4,iosize=1', '-debugcon', 'stdio']
    if trace_pc is not None:
        args += ['-d', 'exec', '-dfilter', f'{trace_pc:#x}+1']
    with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=stderr, bufsize=0) as guest:
        try:
            stamps = []
            for _ in range(7):
                if not select.select([guest.stdout], [], [], 15)[0] or guest.stdout.read(1) != b'T':
                    raise RuntimeError('missing QEMU timing marker')
                stamps.append(time.perf_counter_ns())
            result, _ = guest.communicate(timeout=5)
            if guest.returncode != 33 or len(result) != size:
                raise RuntimeError((guest.returncode, result))
        finally:
            if guest.poll() is None:
                guest.kill()
    return result, [b - a for a, b in zip(stamps[1:], stamps[2:])]


def check():
    rng = random.Random(106)
    for i in range(64):
        regs = [rng.getrandbits(64) for _ in REGS]
        regs[1] = 1 + i
        ops = [(rng.choice(['add', 'sub', 'xor', 'or', 'and', 'mov']),
                rng.choice([0, 2, 3, 4, 5]), rng.randrange(6), rng.choice([REGS, LOW]))
               for _ in range(16)]
        code = assemble([f'{op} {names[d]}, {names[s]}' for op, d, s, names in ops])
        state = pack(regs)
        actual, _ = native(state, code)
        if i % 8 == 0 and oracle(state)[0] != actual:
            raise RuntimeError(f'QEMU mismatch in random case {i}')
        while regs[1]:
            for op, d, s, names in ops:
                a, b = regs[d], regs[s]
                regs[d] = {'add': a+b, 'sub': a-b, 'xor': a^b, 'or': a|b, 'and': a&b,
                           'mov': b}[op] & (MASK if names is REGS else 0xffffffff)
            regs[1] -= 1
        if actual != pack(regs) + RAM:
            raise RuntimeError(f'random case {i} failed')
    # Truncation, memory operand, counter overwrite, invalid opcode, bad branch.
    for bad in ('48', '4801034883e90175f7', '4889c14883e90175f7',
                '48ffd84883e90175f7', '4801d84883e90175f8'):
        if subprocess.run(['./jit'], input=pack(SEED) + bytes.fromhex(bad),
                          timeout=2).returncode != 2:
            raise RuntimeError(f'accepted invalid loop {bad}')
    for invalid_count in (0, 100_000_001):
        invalid = SEED.copy()
        invalid[1] = invalid_count
        if subprocess.run(['./jit'], input=pack(invalid) + code,
                          timeout=2).returncode != 2:
            raise RuntimeError('invalid counter accepted')
    print('PASS: 64 reference cases, 8 also checked in QEMU, 7 rejections', flush=True)


def check_branches():
    # Each pair sets the even-numbered condition true, then false.
    # Use a MOV between producer and branch to exercise flag preservation.
    sign = 1 << 63
    cases = [
        ('jo', 'jno', 'add rax, rbx', (sign-1, 1), (MASK, 1)),
        ('jb', 'jae', 'add eax, ebx', (0xffffffff, 1), (0x7fffffff, 1)),
        ('je', 'jne', 'xor eax, ebx', (MASK, 0xffffffff), (1, 3)),
        ('jbe', 'ja', 'cmp rax, rbx', (1, MASK), (MASK, 1)),
        ('js', 'jns', 'or eax, ebx', (0, 1 << 31), (0, 3)),
        ('jp', 'jnp', 'test rax, rbx', (0x103, MASK), (0x101, MASK)),
        ('jl', 'jge', 'sub rax, rbx', (sign, 1), (sign-1, MASK)),
        ('jle', 'jg', 'cmp eax, ebx', (MASK, 0xffffffff), (1, 0xffffffff)),
    ]
    checks = 0
    for yes, no, op, positive, negative in cases:
        for branch in (yes, no):
            code = assemble([op, 'mov rax, rcx', f'{branch} short done', 'mov r8, r9', 'done:'])
            for pair in (positive, negative):
                state = struct.pack('<6Q', pair[0], 1, 0, pair[1], 17, 39) + XMM
                actual, _ = native(state, code)
                taken = (branch == yes) == (pair == positive)
                if actual != oracle(state)[0] or struct.unpack_from('<6Q', actual)[4] != (17 if taken else 39):
                    raise RuntimeError((op, branch, pair, actual.hex()))
                checks += 1

    # Produce flags in one block, preserve them across a memory operation,
    # and select a different cached destination on each outcome.
    linked = 0
    for yes, no, op, positive, negative in cases:
        for branch in (yes, no):
            code = assemble([op, 'jmp short decide', 'decide: mov rdx, [r8]',
                             f'{branch} short taken', 'mov r9, rcx', 'jmp short start',
                             'taken: mov r9, r8', 'start: xor rax, rdx'], linked=True)
            for pair in (positive, negative):
                state = struct.pack('<6Q', pair[0], 1, 0, pair[1], 0x6000, 39) + XMM
                actual, _ = native(state, code)
                taken = (branch == yes) == (pair == positive)
                if actual != oracle(state)[0] or struct.unpack_from('<6Q', actual)[5] != (0x6000 if taken else 1):
                    raise RuntimeError(('linked', op, branch, pair))
                linked += 1
    # On entry flags come from the selected arm. Subsequent iterations
    # must instead see the flags from SUB RCX,1 on the back edge.
    for branch in ('jp', 'jb', 'jz', 'jl'):
        code = assemble(['cmp rax, rbx', 'jb short alt', 'add rax, rbx',
                         'jmp short start', 'alt: sub rax, rbx',
                         f'start: {branch} short end', 'add r9, rcx', 'end:'], linked=True)
        for a, b in [(1, 2), (MASK, 1), (1 << 62, 1 << 62)]:
            state = struct.pack('<6Q', a, 9, 0, b, 17, 39) + XMM
            if native(state, code)[0] != oracle(state)[0]:
                raise RuntimeError(('loop entry', branch, a, b))
            linked += 1
    print(f'PASS: {linked} cross-block flag comparisons against QEMU', flush=True)

    # A forward edge can preserve flags from an earlier producer at a join.
    # Test parity followed by carry, and carry clearing after logical ops.
    for body in [
        ['cmp rax, rbx', 'jb short join', 'add rax, rbx', 'join:',
         'jp short next', 'mov r9d, eax', 'next:', 'ja short end', 'mov r8, rbx', 'end:'],
        ['and rax, rbx', 'jc short end', 'xor r8, rdx', 'end:'],
        ['test rcx, rbx', 'jbe short end', 'mov rdx, rax', 'end:'],
        ['sub eax, ebx', 'jbe short end', 'mov r9, r8', 'end:'],
    ]:
        code = assemble(body)
        for a, b in [(0, 3), (3, 3), (MASK, 1), (7, 2)]:
            state = struct.pack('<6Q', a, 1, 55, b, 17, 39) + XMM
            if native(state, code)[0] != oracle(state)[0]:
                raise RuntimeError((body, a, b))
            checks += 1

    # No incoming flags, backward edge, jump into an instruction, past
    # the counter decrement, and a branch with an incomplete displacement.
    for body in ('7400', '31c075fc', '31c074014889d8', '31c07401', '31c075'):
        code = bytes.fromhex(body + '4883e90175')
        code += bytes([255 - len(code)])
        if subprocess.run(['./jit'], input=pack(SEED) + code,
                          timeout=2).returncode != 2:
            raise RuntimeError(f'invalid control flow accepted: {body}')
    print(f'PASS: {checks} branch comparisons against QEMU and 5 rejections', flush=True)


def check_vectors():
    rng = random.Random(1062)
    ops = ['paddb', 'paddw', 'paddd', 'paddq', 'psubb', 'psubw', 'psubd', 'psubq',
           'pxor', 'por', 'pand', 'pshufb', 'pavgb', 'pavgw', 'punpcklbw',
           'punpcklwd', 'punpckldq', 'punpcklqdq', 'punpckhbw', 'punpckhwd',
           'punpckhdq', 'punpckhqdq']
    for op in ops:
        code = assemble([f'{op} xmm2, xmm1'])
        state = struct.pack('<6Q', *SEED) + rng.randbytes(48)
        if native(state, code)[0] != oracle(state)[0]:
            raise RuntimeError(f'{op} mismatch')
    # Check every control byte, including ignored bits and high-bit zeroing.
    code = assemble(['pshufb xmm0, xmm1'])
    for base in range(0, 256, 16):
        indices = bytes(range(base, base + 16))
        table = bytes(range(1, 17))
        state = struct.pack('<6Q', *SEED) + table + indices + bytes(16)
        expected = bytes(0 if i & 128 else table[i & 15] for i in indices)
        actual, _ = native(state, code)
        if actual[48:64] != expected or actual != oracle(state)[0]:
            raise RuntimeError(f'PSHUFB mismatch at {base}')
    for body in (['pshufb xmm2, xmm2'],
                 ['cmp rax, rbx', 'pshufb xmm1, xmm2', 'ja short end', 'pand xmm0, xmm1', 'end:'],
                 ['test rcx, r8', 'jp short end', 'paddb xmm0, xmm2', 'end:']):
        code = assemble(body)
        state = pack(SEED)
        if native(state, code)[0] != oracle(state)[0]:
            raise RuntimeError(f'vector alias or flag mismatch: {body}')
    for op in ('pblendw xmm0, xmm1, 1', 'pxor xmm3, xmm0', 'paddd xmm0, [rax]'):
        code = assemble([op])
        if subprocess.run(['./jit'], input=pack(SEED) + code, timeout=2).returncode != 2:
            raise RuntimeError(f'unsupported vector operand accepted: {op}')
    print('PASS: 41 vector comparisons against QEMU and 3 rejections', flush=True)


def check_memory():
    base = 0x6000
    comparisons = 0
    # Compare to both a byte-level reference and the same program in QEMU.
    for width, dst, src in [(4, 'eax', 'r9d'), (8, 'rax', 'r9')]:
        for offset in (0, 1, 3, 7, 63, 127, 128, 256 - width):
            regs = SEED.copy()
            regs[3] = base + offset
            regs[5] = 0xdeadbeef12345678
            state = pack(regs)
            code = assemble([f'mov {dst}, [rbx]', f'mov [rbx], {src}'])
            actual, _ = native(state, code)
            ram = bytearray(RAM)
            regs[0] = int.from_bytes(ram[offset:offset+width], 'little')
            regs[1] = 0  # Counted loop exhausted.
            ram[offset:offset+width] = regs[5].to_bytes(8, 'little')[:width]
            if actual != pack(regs) + ram or actual != oracle(state)[0]:
                raise RuntimeError((width, offset, actual.hex()))
            comparisons += 1

    cases = [
        (base, ['add eax, [rbx+1]', 'jb short end', 'mov r9, rbx', 'end:']),
        (base, ['xor rdx, [rbx+248]', 'jp short end', 'mov r9, rdx', 'end:']),
        (base, ['xor ebx, [rbx+252]']),
        (base, ['add rbx, [rbx+r8*4]']),
        (base-8192, ['add r9, [rbx+8192]']),
        (base+8192, ['xor r8d, [rbx-8192]']),
        # Stores may read RCX. A load may overwrite its own base.
        (base, ['mov [rbx+8], rcx', 'mov rbx, [rbx+8]']),
        (base+128, ['mov [rbx-128], rdx', 'mov r9d, [rbx-125]']),
        (base-8192, ['mov [rbx+8192], rax', 'mov eax, [rbx+8195]']),
        (base+8192, ['mov [rbx-8192], r9d', 'mov rax, [rbx-8192]']),
        (base+0x80000000, ['mov eax, [rbx-2147483648]']),
        (base, ['mov [rbx+r8*8-8], r9', 'mov r8, [rbx+r8*8-8]']),
        (base, ['mov [rbx+rax*2+2], edx', 'mov r9d, [rbx]']),
        (base, ['mov [rbx], rbx', 'mov r9, [rbx]', 'mov [r9+13], r8d']),
        (base, ['cmp rbx, rax', 'mov rdx, [rbx]', 'jb short skip', 'mov [rbx], rax', 'skip:']),
        (base, ['test r8, r8', 'mov [rbx], rax', 'jp short skip', 'mov [rbx], rdx', 'skip:']),
        (base, ['cmp rbx, rbx', 'je short skip', 'mov [rbx-1], rax', 'skip:']),
        (base, ['add rax, rcx', 'mov [rbx+5], edx', 'jnc short skip', 'mov [rbx], r9', 'skip:']),
    ]
    for address, body in cases:
        regs = SEED.copy()
        regs[3] = address
        state = pack(regs)
        code = assemble(body)
        if native(state, code)[0] != oracle(state)[0]:
            raise RuntimeError((address, body))
        comparisons += 1

    # The RAM window is a translator contract. Never send invalid accesses
    # to QEMU, whose address space extends beyond this test buffer.
    faults = 0
    for width, reg in ((4, 'eax'), (8, 'rax')):
        for op in (f'mov {reg}, [rbx]', f'mov [rbx], {reg}',
                   f'add {reg}, [rbx]', f'xor {reg}, [rbx]'):
            code = assemble(['xor edx, edx', op])
            for address in (0, base-1, base+257-width, base+256, MASK, base+(1 << 32)):
                regs = SEED.copy()
                regs[3] = address
                result = subprocess.run(['./jit'], input=pack(regs) + code,
                                        capture_output=True, timeout=2)
                if result.returncode != 3 or result.stderr != b'Guest memory fault at byte 2\n':
                    raise RuntimeError((op, address, result))
                faults += 1
    # The first three stores fit. The fourth begins at the end of RAM.
    regs = SEED.copy()
    regs[1], regs[3], regs[5] = 4, base+232, 8
    code = assemble(['mov [rbx], rax', 'add rbx, r9'])
    result = subprocess.run(['./jit'], input=pack(regs) + code, capture_output=True, timeout=2)
    if result.returncode != 3 or result.stderr != b'Guest memory fault at byte 0\n':
        raise RuntimeError('missed late store fault')
    regs[1] = 3
    if native(pack(regs), code)[0] != oracle(pack(regs))[0]:
        raise RuntimeError('last valid stores differ')
    faults += 1
    comparisons += 1
    for op in ('add rcx, [rbx]', 'xor ecx, [rbx]', 'mov rcx, [rbx]', 'mov ecx, [rbx]', 'mov [rsp], rax',
               'mov eax, [rel start]', 'mov [rbx+r10*4], eax'):
        if subprocess.run(['./jit'], input=pack(SEED) + assemble([op]), timeout=2).returncode != 2:
            raise RuntimeError(f'accepted unsupported memory operation: {op}')
    print(f'PASS: {comparisons} RAM comparisons, {faults} faults and 7 rejections', flush=True)


def check_links():
    # Each JMP ends a cached block. Padding is unreachable on both engines.
    programs = [
        ['add rax, rbx', 'jmp short b', 'b: xor rax, rdx', 'jmp short start',
         'start: add rax, r8'],
        ['mov [rbx+1], rax', 'jmp short start', 'ud2', 'start: mov edx, [rbx+3]'],
        ['pshufb xmm0, xmm1', 'jmp short b', 'b: paddd xmm2, xmm0',
         'jmp short start', 'start: pxor xmm1, xmm2'],
        ['cmp r8, rcx', 'ja short skip', 'add r8, rdx', 'skip: jmp short start',
         'start: test r8, rax', 'jz short done', 'mov [rbx], r8', 'done:'],
        ['mov rdx, [rbx+7]', 'jmp short b', 'db 0xcc', 'b: sub rdx, r8',
         'jmp short start', 'db 0xcc', 'start: mov [rbx+13], rdx', 'add rdx, rcx'],
    ]
    for body in programs:
        code = assemble(body, linked=True)
        for count in (1, 17, 257):
            regs = SEED.copy()
            regs[1], regs[3] = count, 0x6000
            state = pack(regs)
            if native(state, code)[0] != oracle(state)[0]:
                raise RuntimeError((body, count))
    print(f'PASS: {len(programs)*3} linked programs compared with QEMU', flush=True)


def main():
    check_links()
    check_memory()
    check()
    check_branches()
    check_vectors()
    for name, body in CASES.items():
        code = assemble(body)
        for iterations in (1, 31, 20_000_000):
            regs = SEED.copy()
            if name in ('memory', 'indexed'):
                regs[3] = 0x6000
            if name == 'indexed':
                regs[5] = 31
            regs[1] = iterations
            state = pack(regs)
            actual, jit = native(state, code)
            expected, tcg = oracle(state)
            if expected != actual:
                raise RuntimeError((name, iterations, actual.hex(), expected.hex()))
        print(f'{name}: PASS x3, {iterations} iterations')
        j, q = statistics.median(jit), statistics.median(tcg)
        print(f'  JIT {j/1e6:.2f} ms, TCG {q/1e6:.2f} ms, TCG/JIT {q/j:.2f}x', flush=True)
        print('  samples (ns)', jit, tcg, flush=True)
    print(f'PASS: {oracle_runs} QEMU state comparisons across the differential suite')


if __name__ == '__main__':
    main()
