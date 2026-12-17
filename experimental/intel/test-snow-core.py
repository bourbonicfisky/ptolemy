# SPDX-License-Identifier: GPL-2.0-or-later
"""Check Snow's integer, SSE and branch shortcuts against stock TCG."""
import argparse
import os
from pathlib import Path
from statistics import median
import struct
import subprocess
import tempfile

from jit import bench, core_cases
from vm_storage import vm_root


LOOPS = {
    'mixed SSE': ['add rax, rdx', 'addss xmm0, xmm1', 'adc r8, rbx',
                  'mulps xmm0, xmm2', 'xor rdx, r8', 'subss xmm0, xmm1',
                  'add rbx, rax'] * 2,
    'direct call': ['call .callee', 'add r8, rax', 'jmp short .done',
                    '.callee:', 'lea rax, [rax+rdx]', 'ret', '.done:'],
    'flags': ['inc eax', 'seto bl', 'setp dl', 'adc r8, r9', 'setnp r9b'] * 3,
}


def check(qemu, baseline, rounds, name, body, first=bench.MASK, count=1, setup=()):
    bench.assemble([*setup, 'start:', *body], linked=True)
    state = struct.pack('<6Q12f', first, count, *bench.SEED[2:],
                        *([1.25]*4 + [0.25]*4 + [1.0]*4))
    expected, _ = bench.oracle(state, qemu=baseline or qemu)
    samples = [[], []]
    timed = baseline and count > 1
    for i in range(rounds if timed else 1):
        for index in ((i % 2, 1 - i % 2) if timed else (1,)):
            data, times = bench.oracle(state, qemu=(baseline, qemu)[index],
                                       cpu='core2duo,pt-snow-jit=on',
                                       stderr=subprocess.DEVNULL)
            if data != expected:
                raise RuntimeError((name, body, data.hex(), expected.hex()))
            samples[index].extend(times)
    if timed:
        before, after = (median(times) / count for times in samples)
        print(f'{name}: {before:.3f} -> {after:.3f} ns/iteration ({before/after:.3f}x)')


def clock(qemu, baseline, rounds):
    """Time matched clock loops. Check invariants since timestamps vary."""
    count, divisor = 500000, 1000000
    state = bench.pack([0, count, 0, divisor, 0, 0])
    read = ['rdtsc', 'mov r10d, edx', 'shl r10, 32', 'or r10, rax',
            'cmp r10, r8', 'adc r9d, 0', 'mov r8, r10']
    # First divide the high word. Carry its remainder into EDX:EAX
    # for the low word, then reassemble the full quotient.
    divide = ['mov esi, eax', 'mov eax, edx', 'xor edx, edx', 'div ebx',
              'mov r11d, eax', 'mov eax, esi', 'div ebx', 'shl r11, 32', 'or rax, r11']
    engines = [baseline, qemu] if baseline else [qemu]
    for name, body in [('clock', read), ('clock + two DIV32', read + divide)]:
        bench.assemble(body)
        samples = [[] for _ in engines]
        for i in range(rounds):
            order = range(len(engines))
            for index in (reversed(order) if i % 2 else order):
                result, times = bench.oracle(state, qemu=engines[index],
                                             cpu='core2duo,pt-snow-jit=on',
                                             stderr=subprocess.DEVNULL)
                a, remaining, d, b, stamp, backwards = struct.unpack_from('<6Q', result)
                expected = (divmod(stamp, divisor) if body != read else
                            (stamp & 0xffffffff, stamp >> 32))
                if (not stamp or backwards or remaining or b != divisor or
                        (a, d) != expected or result[48:] != bench.XMM + bench.RAM):
                    raise RuntimeError((name, engines[index], result.hex(), expected))
                samples[index].extend(times)
        values = [f'{median(times) / count:.3f}' for times in samples]
        print(f"{name}: {' -> '.join(values)} ns/iteration")


def memory(qemu, baseline, rounds):
    """Compare 16 KiB per iteration, including persistent fallback cases."""
    for op, offset, reverse in [
            ('movsb', 0, False), ('stosb', 0, False),
            ('movsd', 0, False), ('stosd', 0, False),
            ('movsq', 0, False), ('stosq', 0, False),
            ('movsd', 1, False), ('stosd', 1, False),
            ('movsd', 0, True), ('stosd', 0, True)]:
        width = 1 << 'bwdq'.index(op[-1])
        start = 16384 - width if reverse else offset
        name = ('reverse ' if reverse else 'unaligned ' if offset else '') + op
        body = ['mov r10, rdi', 'mov r11, rcx',
                f'mov edi, {0x120000 + start}', f'mov esi, {0x100000 + start}',
                f'mov ecx, {16384 // width}', 'std' if reverse else 'cld',
                f'rep {op}', 'cld', 'mov r8, rdi', 'mov r9, rsi', 'mov rdx, rcx',
                'mov rdi, r10', 'mov rcx, r11']
        check(qemu, baseline, rounds, name, body, count=1024)


def vector(qemu, baseline, rounds):
    # Distinct lanes, signed saturation, unsigned products and aliases.
    seed = ['mov rax, 0x80007fff00ff0080', 'movq xmm0, rax',
            'mov rax, 0xfffffffedcba9876', 'movq xmm1, rax',
            'punpcklqdq xmm0, xmm1', 'pshufd xmm1, xmm0, 0x1b']
    for op in ('packsswb', 'pmuludq', 'movss'):
        for src in ('xmm0', 'xmm1', 'xmm15'):
            check(qemu, None, 1, op, [*seed, 'movaps xmm15, xmm1', f'{op} xmm0, {src}'])
    for imm in (0, 0x55, 0xaa, 0xff, 0x44, 0xee, 0x88, 0xdd, 0x39):
        check(qemu, None, 1, 'shuffle', [*seed, f'shufps xmm0, xmm1, {imm}',
                                        f'shufps xmm1, xmm1, {imm}'])
    for stop in (['movss xmm0, [abs 0x6001]'], ['addss xmm0, xmm1'],
                 ['pxor xmm0, xmm0'], ['pshufd xmm0, xmm1, 0x39'],
                 ['jmp short .skip', 'pcmpeqd xmm0, xmm0', '.skip:']):
        check(qemu, None, 1, 'chain barrier', [*seed, 'punpckldq xmm0, xmm1',
                  *stop, 'pshufd xmm1, xmm0, 0x1b', 'pmuludq xmm0, xmm1'])
    check(qemu, None, 1, '32-bit vector', [*core_cases.compatibility32([
        'pshufd xmm0, xmm1, 0x39', 'movss xmm1, xmm0', 'pmuludq xmm0, xmm1',
        'packsswb xmm1, xmm0']), 'mov rdi, r10', 'mov rcx, r11'])
    for name, seq in [
        ('lane merge', ['movss xmm0, xmm1', 'shufps xmm0, xmm0, 0x55', 'shufps xmm0, xmm2, 0x44']),
        ('integer', ['pmuludq xmm0, xmm1', 'packsswb xmm1, xmm0', 'punpckldq xmm0, xmm2']),
        ('chain', ['punpckldq xmm0, xmm1', 'pshufd xmm1, xmm0, 0x39', 'punpckhdq xmm0, xmm1']),
    ]:
        check(qemu, baseline, rounds, name, seq * 3, count=500000, setup=seed)
    print('PASS: SSE chains, register aliases, memory and helper barriers, 32-bit mode')


def scalar(qemu, baseline, rounds):
    """Exercise indexed scalar moves and arithmetic with the normal Snow JIT."""
    # Nonzero upper lanes, unaligned accesses, register merge and XMM15.
    check(qemu, None, 1, 'scalar moves', [
        'mov ebx, 0x6000', 'movaps xmm15, xmm2', 'movss xmm15, [rbx+3]',
        'movdqu [rbx+33], xmm15', 'movss xmm0, xmm15', 'movss [rbx+53], xmm0',
        'movss xmm2, [rbx+53]', 'movss [rbx+73], xmm15',
    ])
    # Exactly four bytes available at the end of the mapped 2 MiB region.
    check(qemu, None, 1, 'end of mapping', [
        'mov ebx, 0x1ffffc', 'movss [rbx], xmm1', 'movss xmm0, [rbx]',
        'movss [abs 0x6061], xmm0',
    ])
    # XMM loads in a 32-bit code segment, as used by the game.
    compat = core_cases.compatibility32([
        'mov esi, 0x6040', 'mov ecx, 3', 'movss xmm0, [esi+ecx*4]',
        'subss xmm0, xmm1', 'movss [esi+ecx*4+64], xmm0',
    ]) + ['mov rdi, r10', 'mov rcx, r11']
    check(qemu, None, 1, 'compatibility scalar', compat)

    index = ['mov ebx, 0x6040', 'mov edx, ecx', 'and edx, 3']
    load = 'movss xmm0, [rbx+rdx*4]'
    store = 'movss [rbx+rdx*4+64], xmm0'
    for name, ops in [
        ('moves', [load, store]),
        ('indexed', [load, 'subss xmm0, xmm1', 'addss xmm0, xmm2', store]),
        ('memory operand', [load, 'mulss xmm0, xmm1', 'subss xmm0, [rbx+16]', store]),
        ('cancellation', [load, 'subss xmm0, xmm0', 'addss xmm0, xmm1', store]),
    ]:
        body = [*index, *ops * 3, 'cmp ecx, 1', 'jne .next', 'stmxcsr [abs 0x6004]', '.next:']
        check(qemu, baseline, rounds, name, body, count=300000 if baseline else 1,
              setup=['mov dword [abs 0x6000], 0x1fa0', 'ldmxcsr [abs 0x6000]'])
    print('PASS: indexed MOVSS, lane clearing, register merge, cross-mode scalar operations')


def division(qemu, baseline, rounds):
    """Check 32-bit DIV with the normal Snow JIT options, including #DE."""
    for high, divisor in [(0, 1), (6, 7), (0x80000000, 0xffffffff),
                          (0xfffffffe, 0xffffffff)]:
        # Include high garbage in the source registers and require zero
        # extension of both outputs. Exercise an operand aliased to EAX.
        for operand in ('ebx', 'eax', 'dword [abs 0x6004]'):
            body = [f'mov rdx, {0xabcd00000000 | high}', 'mov rax, -1',
                    f'mov rbx, {0x123400000000 | divisor}',
                    'mov [abs 0x6004], ebx', f'div {operand}']
            check(qemu, baseline, rounds, 'wide dividend', body)
    # Keep the divisor dynamic. Fold every quotient and remainder into
    # the next input and compare the full final state with stock TCG.
    # Setting bit 31 of the divisor and clearing it in EDX prevents #DE.
    check(qemu, None, 1, '8192 variable dividends', [
        'mov esi, 8192', '.next_div:', 'imul ebx, ebx, 1664525',
        'add ebx, 1013904223', 'mov r9d, ebx', 'bts r9d, 31',
        'xor edx, ebx', 'btr edx, 31', 'add eax, r8d', 'div r9d',
        'rol r8d, 7', 'xor r8d, eax', 'add r8d, edx', 'dec esi', 'jnz .next_div',
    ])
    # A real compatibility-mode call leaves the return address in EBX.
    compat = core_cases.compatibility32([
        'mov edx, 999', 'mov eax, -1', 'mov esi, 1000', 'div esi',
    ]) + ['mov rdi, r10', 'mov rcx, r11']
    check(qemu, baseline, rounds, '32-bit compatibility DIV', compat)

    # Install only vector zero. A missed exception, wrong saved RIP, or
    # unexpected fault hits UD2 and cannot complete the oracle handshake.
    for high, divisor, operand in [(0, 0, 'ebx'), (3, 3, 'ebx'),
                                   (8, 7, 'dword [abs 0x6004]'), (1, 1, 'edx')]:
        body = ['mov rax, 0x8e0000080000', 'mov [abs 0x5000], rax',
                'mov qword [abs 0x5008], 0', 'lea rax, [rel .handler]',
                'mov [abs 0x5000], ax', 'mov word [abs 0x5010], 15',
                'mov qword [abs 0x5012], 0x5000', 'lidt [abs 0x5010]',
                'mov rax, -1', f'mov edx, {high}', f'mov ebx, {divisor}',
                'mov [abs 0x6004], ebx', '.fault:', f'div {operand}', 'ud2',
                '.handler:', 'lea r8, [rel .fault]', 'cmp [rsp], r8', 'jne .bad',
                'lea r8, [rel .resume]', 'mov [rsp], r8', 'iretq',
                '.bad:', 'ud2', '.resume:']
        check(qemu, baseline, rounds, 'divide exception', body)
    print('PASS: DIV32 variable inputs, aliases, memory, compatibility mode and precise #DE', flush=True)
    if baseline:
        for name, body in [
            ('low', ['xor edx, edx']),
            ('wide', ['mov edx, 999']),
            ('two-stage', ['mov r9d, eax', 'mov eax, r8d', 'xor edx, edx',
                           'div ebx', 'mov r8d, eax', 'mov eax, r9d']),
        ]:
            check(qemu, baseline, rounds, name,
                  ['mov ebx, 1000', 'add r8d, 1234567', *body, 'div ebx', 'add eax, edx'],
                  count=1_000_000)


def run(qemu, baseline, rounds):
    vector(qemu, baseline, rounds)
    division(qemu, baseline, rounds)
    scalar(qemu, baseline, rounds)
    for name, body in LOOPS.items():
        check(qemu, baseline, rounds, name, body, count=1_000_000)
    save = ['pushfq', 'pop qword [abs 0x6070]', 'mov r9, rsp']
    check(qemu, baseline, rounds, 'redirected return',
          ['call .callee', 'ud2', '.redirect:', 'inc rdx', 'jmp short .done',
           '.callee:', 'lea r8, [rel .redirect]', 'mov [rsp], r8', 'ret', '.done:', *save])
    check(qemu, baseline, rounds, 'adjusted return',
          ['push rdx', 'call .callee', 'jmp short .done', '.callee:', 'ret 8', '.done:', *save])
    check(qemu, baseline, rounds, 'jump', ['stc', 'jmp short .ok', 'ud2', '.ok:', *save])
    # Run a direct call through colliding aliases, then rewrite its callee.
    # Return the caller PC from the stack plus a patchable immediate.
    # Repeat with the target on the next page to exercise the fallback.
    for entry in (0x100000, 0x10fffa):
        code = bytes.fromhex('e8 01000000 c3 8b0424 83c000 c3')
        check(qemu, baseline, rounds, 'modified aliased callee', [
            'mov qword [abs 0x3080], 0x83', 'mov rax, cr3', 'mov cr3, rax',
            f'mov esi, {entry}', f'mov ebx, {entry + (32 << 20)}',
            f'mov rax, {int.from_bytes(code[:8], "little")}', 'mov [rsi], rax',
            f'mov rax, {int.from_bytes(code[8:], "little")}', 'mov [rsi+8], rax',
            'call rsi', 'mov edx, eax', 'call rbx', 'mov r8d, eax',
            'mov byte [rbx+11], 17', 'call rsi', 'mov r9d, eax', 'call rbx',
        ])
    # Populate all four slots with the same function at 32 MiB intervals.
    # Modify the function through its final alias, then revisit each target.
    # Each resulting pair in test RAM must change from 7 to 11.
    check(qemu, baseline, rounds, 'four-way retirement', [
        'mov qword [abs 0x3080], 0x83', 'mov qword [abs 0x3100], 0x83',
        'mov qword [abs 0x3180], 0x83', 'mov rax, cr3', 'mov cr3, rax',
        'mov rax, 0xc300000007b8', 'mov [abs 0x100000], rax', 'mov esi, 0x6000',
        '.pass:', 'mov ebx, 0x100000', '.next:', 'call rbx',
        'mov [rsi], eax', 'add esi, 4', 'add ebx, 0x2000000',
        'cmp ebx, 0x8100000', 'jb .next', 'mov byte [abs 0x6100001], 11',
        'cmp esi, 0x6020', 'jb .pass',
    ])
    for target in (['ret'], ['add dword [esp], 2', 'ret']):
        # Skip the two-byte INC pair on the rewritten return path.
        compat = core_cases.compatibility32([
            'mov eax, 0x7fffffff', 'stc', 'call .callee', 'inc eax', 'inc edx',
            'jmp short .done', '.callee:', *target, '.done:', 'pushfd', 'pop edx',
        ])
        check(qemu, baseline, rounds, 'compatibility return', compat + ['mov r9, rsp'])
    for width, reg in zip((8, 16, 32, 64), ('al', 'ax', 'eax', 'rax')):
        for op in ('add', 'adc', 'sub', 'sbb', 'xor'):
            check(qemu, baseline, rounds, op,
                  ['stc', f'{op} {reg}, 1', 'setp dl', 'setnp bl', 'setc r8b', *save],
                  first=0x807fff01007fffff)
        for op, initial in [('inc', (1 << (width-1))-1), ('dec', 1 << (width-1))]:
            for carry, value in [('stc', initial), ('clc', initial+1)]:
                check(qemu, baseline, rounds, reg,
                      [carry, f'{op} {reg}', 'seto bl', 'setp dl', 'setc r8b', *save], value)
    print('PASS: mixed integer/SSE, direct and redirected returns, stack, lazy OF/PF/CF')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--baseline', type=Path)
    focus = parser.add_mutually_exclusive_group()
    focus.add_argument('--vector', action='store_true', help='only check and time SSE chains')
    focus.add_argument('--scalar', action='store_true', help='only check and time scalar SSE')
    focus.add_argument('--division', action='store_true', help='only check and time DIV32')
    focus.add_argument('--clock', action='store_true', help='time RDTSC with and without two DIV32')
    focus.add_argument('--memory', action='store_true', help='run the REP benchmarks only')
    parser.add_argument('--rounds', type=int, default=4)
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error('Rounds must be positive')
    engines = [p.resolve(strict=True) if p else None for p in (args.candidate, args.baseline)]
    os.environ.setdefault('QEMU_DATA', '/Applications/UTM.app/Contents/Resources/qemu')
    with tempfile.TemporaryDirectory(dir=vm_root()) as work:
        os.chdir(work)
        suite = (vector if args.vector else scalar if args.scalar else memory if args.memory else
                 division if args.division else clock if args.clock else run)
        suite(*engines, args.rounds)
