"""Differential CPU cases for the private x86 system emulator."""
from . import bench
from statistics import median


def assemble_context_flush():
    # Alternate two physical code pages at a single virtual address, without
    # modifying either function after the first call. Exercise both fresh
    # translation and hash-table refills after CR3 changes.
    bench.assemble([
        'mov qword [abs 0x3008], 0x200083', 'mov rdx, cr3', 'mov cr3, rdx',
        'mov esi, 0x100000', 'mov ebx, 0x300000',
        'mov rax, 0xc300000001b8', 'mov [rsi], rax',  # mov eax,1 / ret
        'mov rax, 0xc300000002b8', 'mov [rbx], rax',
        'xor r9d, r9d', 'mov r8d, 256', '.remap:',
        'xor dword [abs 0x3008], 0x200000', 'mov cr3, rdx',
        'call rbx', 'add r9d, eax', 'dec r8d', 'jnz .remap'])


def strings(compare, qemu, rounds):
    address32(compare, qemu, rounds)
    # Each persistent fallback must advance the exact guest indices and
    # count, including the first and second retry and the final iteration.
    for op in ('movsd', 'stosd'):
        for count in (17, 18, 33, 34, 49, 50):
            body = ['mov r10, rdi', 'mov r11, rcx', 'mov eax, 0x76543210',
                    'mov edi, 0x6005', 'mov esi, 0x6001', f'mov ecx, {count}',
                    f'rep {op}', 'mov r8, rsi', 'mov r9, rdi', 'mov rdx, rcx',
                    'mov rdi, r10', 'mov rcx, r11']
            compare(qemu, body, bench.pack(bench.SEED), [])
    # Two virtual pages map to the same RAM. The first batch has fewer
    # than 16 elements before the page boundary. Check forward propagation
    # across the boundary followed by another independent REP.
    body = ['mov r10, rdi', 'mov r11, rcx', 'mov qword [abs 0x3008], 0x83',
            'mov rdx, cr3', 'mov cr3, rdx', 'mov esi, 0x10fff4',
            'mov dword [rsi], 0x78563412', 'mov edi, 0x30fff8',
            'mov ecx, 64', 'rep movsd', 'mov r8, rsi', 'mov r9, rdi',
            'mov esi, 0x10fff8', 'mov edi, 0x6000', 'mov ecx, 64', 'rep movsd',
            'mov rdx, rcx', 'mov rdi, r10', 'mov rcx, r11']
    compare(qemu, body, bench.pack(bench.SEED), [])
    # Cross a split word in either direction. The destination can be an
    # alias just one byte ahead of the source in the direction of copying.
    for reverse in (False, True):
        for op in ('movsd', 'stosd'):
            for delta, offset in ((1, 1), (4, 1), (4, 0)):
                src = (0x110040 if reverse else 0x10ffbc) + offset
                dst = src + 0x200000 + (-delta if reverse else delta)
                body = ['mov r10, rdi', 'mov r11, rcx', 'mov qword [abs 0x3008], 0x83',
                        'mov rdx, cr3', 'mov cr3, rdx', f'mov esi, {src}', f'mov edi, {dst}',
                        'mov eax, 0x78563412', 'mov [rsi], eax', 'mov ecx, 40',
                        'std' if reverse else 'cld', f'rep {op}', 'cld',
                        'mov r8, rsi', 'mov r9, rdi', 'mov rdx, rcx',
                        'mov esi, 0x10ff80', 'mov edi, 0x6000', 'mov ecx, 64',
                        'rep movsd', 'mov rdi, r10', 'mov rcx, r11']
                compare(qemu, body, bench.pack(bench.SEED), [])
    print('PASS: REP retry boundaries, split words and overlapping physical aliases', flush=True)
    for op in ('movsb','movsw','movsd','movsq','stosb','stosw','stosd','stosq'):
        width = 1 << 'bwdq'.index(op[-1])
        for dst, count, backwards in [(128, 128//width, False), (width, 24, False),
                                      (128-width, 17, True),
                                      (255-width, 20, True)]:
            src = 128 if backwards else 0
            code = ['mov r10, rdi', 'mov r11, rcx', 'mov rax, 0x1122334455667788',
                    f'mov edi, {0x6000+dst}', f'mov esi, {0x6000+src}',
                    f'mov ecx, {count}', 'std' if backwards else 'cld', f'rep {op}',
                    'cld', 'mov r8, rsi', 'mov r9, rdi', 'mov rdx, rcx',
                    'mov rdi, r10', 'mov rcx, r11']
            compare(qemu, code, bench.pack(bench.SEED), [])
    # Cross a page into new RAM and copy back into the observable fixture.
    for count in [0, 1, 16, 17, 64, 65536, 65537]:
        code = ['mov r10, rdi', 'mov r11, rcx', 'mov edi, 0x10fff0',
                'mov eax, 0x5a', f'mov ecx, {count}', 'rep stosb',
                'mov r8, rdi', 'mov r9, rcx', 'mov esi, 0x10fff0',
                'mov edi, 0x6000', 'mov ecx, 256', 'rep movsb',
                'mov rdi, r10', 'mov rcx, r11']
        compare(qemu, code, bench.pack(bench.SEED), [])
    print('PASS: REP widths, overlap, reverse, zero, page and interrupt boundaries', flush=True)
    if rounds:
        for op in ('movsb', 'stosb', 'movsq', 'stosq'):
            state = bench.SEED.copy()
            state[1] = 1024
            code = ['mov r10, rdi', 'mov r11, rcx', 'mov edi, 0x120000',
                    'mov esi, 0x100000', 'mov ecx, '+str(16384 if op[-1]=='b' else 2048),
                    f'rep {op}', 'mov rdi, r10', 'mov rcx, r11']
            stock, jit = [], []
            for i in range(rounds):
                a,b = compare(qemu, code, bench.pack(state), [], i % 2)
                stock.extend(a)
                jit.extend(b)
            a,b = median(stock),median(jit)
            print(f'REP {op} 16 MiB: TCG {a/1e6:.3f} ms, JIT {b/1e6:.3f} ms, {a/b:.2f}x',flush=True)


def compatibility32(body):
    # The oracle fits in one boot sector. Selector zero is never loaded,
    # so the three descriptors can start at offset eight without padding.
    return ['mov r10, rdi', 'mov r11, rcx',
        'lea rax, [rel .code64 - 8]', 'mov [abs 0x5002], rax', 'mov word [abs 0x5000], 31',
        'lgdt [abs 0x5000]', 'lea rbx, [rel .resume]', 'push 24',
        'lea rax, [rel .compat]', 'push rax', 'retfq',
        '.code64: dq 0x00af9a000000ffff, 0x00cf92000000ffff, 0x00cf9a000000ffff',
        'bits 32', '.compat:', 'mov ax, 16', 'mov ds, ax', 'mov es, ax',
        *body,
        'push 8', 'push ebx', 'retf', 'bits 64', '.resume:',
    ]


def address32(compare, qemu, rounds):
    # Long mode with a32 exercises the 32-bit address path and exposes
    # upper register bits. Check both the copied bytes and final indices.
    save = ['mov r10, rdi', 'mov r11, rcx', 'mov eax, 0x12345678']
    restore = ['cld', 'mov r8, rsi', 'mov r9, rdi', 'mov rdx, rcx',
               'mov rdi, r10', 'mov rcx, r11']
    for op in ('movsb', 'movsw', 'movsd', 'stosb', 'stosw', 'stosd'):
        width = 1 << 'bwd'.index(op[-1])
        for src, dst, count, reverse in [(0, 128, 128 // width, False),
                                          (0, width, 24, False),
                                          (128, 240, 20, True),
                                          (0, 129, 23, False),
                                          (0, 64, 0, False)]:
            body = save + [f'mov rsi, {0x100006000 + src}', f'mov rdi, {0x200006000 + dst}',
                           f'mov rcx, {0x300000000 + count}', 'std' if reverse else 'cld',
                           f'a32 rep {op}'] + restore
            compare(qemu, body, bench.pack(bench.SEED), [])
    # Alias the final 2 MiB of 32-bit address space to the first 2 MiB.
    # Fill across 4 GiB and read back through the same wrapping addresses.
    body = save + ['mov qword [abs 0x2018], 0x4003', 'mov qword [abs 0x4ff8], 0x83',
                   'mov rbx, cr3', 'mov cr3, rbx', 'mov edi, 0xffffffc0',
                   'mov ecx, 32', 'a32 rep stosd', 'mov ebx, edi',
                   'mov esi, 0xffffffc0', 'mov edi, 0x6000', 'mov ecx, 32',
                   'a32 rep movsd'] + restore
    compare(qemu, body, bench.pack(bench.SEED), [])
    # The reverse path wraps both indices through zero. Return the
    # copied bytes through the oracle's observed RAM window.
    body = save + ['mov qword [abs 0x2018], 0x4003', 'mov qword [abs 0x4ff8], 0x83',
                   'mov rbx, cr3', 'mov cr3, rbx', 'mov edi, 0x40', 'std',
                   'mov ecx, 40', 'a32 rep stosd', 'mov ebx, edi',
                   'mov esi, 0x40', 'mov edi, 0x609c', 'mov ecx, 40',
                   'a32 rep movsd'] + restore
    compare(qemu, body, bench.pack(bench.SEED), [])
    # Also execute unprefixed strings in a flat 32-bit code segment, as
    # used by 32-bit applications on a 64-bit Snow Leopard kernel.
    compat = compatibility32([
        'mov eax, 0x12345678', 'mov edi, 0x10ffc0', 'push 64', 'pop ecx', 'rep stosd',
        'mov esi, 0x10ffc0', 'mov edi, 0x6000', 'push 64', 'pop ecx', 'rep movsd',
    ]) + restore
    compare(qemu, compat, bench.pack(bench.SEED), [])
    print('PASS: 32-bit REP compatibility mode, overlap, direction, zero count and wrap at 4 GiB', flush=True)
    if rounds:
        state = bench.SEED.copy()
        state[1] = 1024
        for op in ('movsd', 'stosd'):
            body = save + ['mov edi, 0x120000', 'mov esi, 0x100000', 'mov ecx, 4096',
                           f'a32 rep {op}'] + restore
            stock, jit = [], []
            for i in range(rounds):
                a, b = compare(qemu, body, bench.pack(state), [], i % 2)
                stock.extend(a)
                jit.extend(b)
            a, b = median(stock), median(jit)
            print(f'a32 REP {op} 16 MiB: TCG {a/1e6:.3f} ms, JIT {b/1e6:.3f} ms, {a/b:.2f}x', flush=True)


def integers(compare, qemu, rounds):
    for ax, bx in [('eax', 'ebx'), ('rax', 'rbx')]:
        for hi, divisor in [(0, 1), (0, 17), (0, 0xffffffffffffffff), (5, 7)]:
            compare(qemu, ['mov rax, -1', f'mov rdx, {hi}', f'mov rbx, {divisor}',
                           f'div {bx}'], bench.pack(bench.SEED), [])
        compare(qemu, ['mov rax, -1', 'xor edx, edx', f'div {ax}'], bench.pack(bench.SEED), [])
        if rounds:
            state = bench.SEED.copy()
            state[1] = 3000000
            stock, jit = [], []
            for i in range(rounds):
                a, b = compare(qemu, ['mov ebx, 37', 'xor edx, edx', 'add rax, r8',
                                      f'div {bx}', 'add rax, rdx'], bench.pack(state), [], i % 2)
                stock.extend(a)
                jit.extend(b)
            print(f'DIV {bx}: {median(stock)/median(jit):.2f}x', flush=True)
    print('PASS: unsigned division, register alias and wide dividend', flush=True)
