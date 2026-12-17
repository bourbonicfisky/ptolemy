"""Compare Ptolemy NEON with stock TCG inside the same private emulator."""
import argparse
import os
from pathlib import Path
import random
import statistics
import struct
import tempfile

from jit import bench, core_cases, fp_cases
from vm_storage import vm_root

SHUFFLE_ENABLED = os.environ.get('PT_SNOW_SHUFFLE') == '1'
SELECTED_NEON = os.environ.get('PT_SNOW_NEON') == '1'
SHUFFLE_OPS = {'unpcklps', 'unpckhps', 'unpcklpd', 'unpckhpd', 'shufps'}
OPS = ['unpcklps', 'unpckhps', 'unpcklpd', 'unpckhpd',
       'pshufb', 'pavgb', 'pavgw', 'punpcklbw', 'punpcklwd', 'punpckldq',
       'punpcklqdq', 'punpckhbw', 'punpckhwd', 'punpckhdq', 'punpckhqdq',
       'pmaddwd', 'pmulhw', 'pmulhuw', 'packssdw', 'packuswb']


def compare(qemu, body, state, expected, reverse=False, *, selected_shuffle=False):
    bench.assemble(body)
    if not SHUFFLE_ENABLED:
        expected = set(expected) - SHUFFLE_OPS
        if selected_shuffle and SELECTED_NEON:
            expected.add('shufps')
    results = {}
    for enabled in ([True, False] if reverse else [False, True]):
        with tempfile.TemporaryFile() as log:
            cpu = 'core2duo' + (',pt-snow-jit=on,pt-snow-div=on' if enabled else '')
            try:
                results[enabled] = bench.oracle(state, qemu=qemu, cpu=cpu, stderr=log)
            except RuntimeError as error:
                # A translator assertion can exit before the timing marker.
                # Report the exact reproducer before closing its temporary log.
                log.seek(max(0, log.seek(0, os.SEEK_END) - 2048))
                detail = log.read().decode(errors='replace')
                raise RuntimeError(f'{cpu} failed on {body!r}\n{detail}') from error
            log.seek(0)
            actual = {line.split()[-1].decode().lower() for line in log if line.startswith(b'pt-jit translated ')}
            if actual != (set(expected) if enabled else set()):
                raise RuntimeError((body, enabled, actual))
    if results[False][0] != results[True][0]:
        raise RuntimeError(('Guest state mismatch', body))
    return results[False][1], results[True][1]


def check_code_invalidation(qemu):
    # Map the first 2 MiB twice. A RIP-relative LEA must return the PC of
    # the alias used to call it. Changing its displacement through either
    # alias must retire both translations, even across a page boundary.
    # 32 MiB forces a jump-cache collision, exercising both ways.
    for entry, offset in ((0x100000, 2), (0x10fffc, 2), (0x100000, 32), (0x10fffc, 32)):
        alias = entry + (offset << 20)
        pde = 0x3000 + (offset // 2) * 8
        body = [f'mov qword [abs {pde}], 0x83', 'mov rax, cr3', 'mov cr3, rax',
                f'mov esi, {entry}', f'mov ebx, {alias}',
                # lea eax,[rip+0] followed by ret
                'mov rax, 0xc300000000058d', 'mov [rsi], rax',
                'call rsi', 'mov edx, eax', 'call rbx', 'mov r8d, eax',
                'mov dword [rbx+2], 17', 'call rsi', 'mov r9d, eax',
                'call rbx']
        bench.assemble(body)
        for cpu in ('core2duo', 'core2duo,pt-snow-jit=on'):
            result, _ = bench.oracle(bench.pack(bench.SEED), qemu=qemu, cpu=cpu)
            regs = struct.unpack_from('<6Q', result)
            if regs != (alias + 23, 0, entry + 6, alias, alias + 6, entry + 23):
                raise RuntimeError(('Stale translation or incorrect relative PC', cpu, regs))
    print('PASS: RIP-relative code, virtual aliases and cross-page invalidation', flush=True)


def check_context_flush(qemu):
    core_cases.assemble_context_flush()
    for cpu in ('core2duo', 'core2duo,pt-snow-jit=on'):
        result, _ = bench.oracle(bench.pack(bench.SEED), qemu=qemu, cpu=cpu)
        if struct.unpack_from('<Q32xQ', result) != (2, 384):
            raise RuntimeError(('Stale translation after address-space change', cpu))
    print('PASS: indirect calls follow 256 alternating physical mappings', flush=True)


def check_dispatch_logging(qemu):
    # Revisit a cached return target. With execution logging enabled,
    # even a hit must pass through log_cpu_exec on every indirect call.
    entry = 0x100000
    bench.assemble([f'mov esi, {entry}', 'mov byte [rsi], 0xc3'] + ['call rsi'] * 8)
    options = dict(qemu=qemu, cpu='core2duo,pt-snow-jit=on')
    expected, _ = bench.oracle(bench.pack(bench.SEED), **options)
    with tempfile.TemporaryFile() as log:
        actual, _ = bench.oracle(bench.pack(bench.SEED), stderr=log, trace_pc=entry, **options)
        log.seek(0)
        pc = f'/{entry:016x}/'.encode()
        calls = sum(line.startswith(b'Trace ') and pc in line for line in log)
    if actual != expected or calls < 6 * 8:  # six repetitions in guest.asm
        raise RuntimeError(('Incorrect indirect branch logging', calls))
    print('PASS: repeated indirect calls remain visible to execution logging', flush=True)


def check_inline_sd(qemu, rounds):
    """Prove execution and fallback separately from timing the warm loop."""
    from unittest.mock import patch

    def execute(enabled, audit=False, cpu='core2duo,pt-snow-jit=on'):
        with patch.dict(os.environ, PT_SNOW_INLINE_SD=str(int(enabled)),
                        PT_SNOW_AUDIT=str(int(audit))), tempfile.TemporaryFile() as log:
            result, ns = bench.oracle(state, qemu=qemu, cpu=cpu, stderr=log)
            log.seek(0)
            verified = any(line.startswith(b'pt-region verified sd ') for line in log)
            return result, ns, verified

    # Keep signaling NaNs in the untouched high halves. Repeated guest
    # entries reload MXCSR, so an inexact operation cannot prime the next one.
    def initial(count, x):
        return (struct.pack('<6Q', bench.SEED[0], count, *bench.SEED[2:])
                + b''.join(struct.pack('<dQ', v, 0x7ff0000000000001)
                           for v in (x, 0.1, 1.0000001)))

    for opcode, rhs in [('addsd', 'xmm1'), ('subsd', '[abs 0x6040]'), ('mulsd', 'xmm0')]:
        for flags, x, fast in [(0x1fa0, 1.25, True), (0x1f80, 1.25, False),
                               (0x3fa0, 1.25, False), (0x1fa0, 2.0**-511, False)]:
            state = initial(1, x)
            bench.assemble(['movdqu [abs 0x6040], xmm1',
                            f'mov dword [abs 0x6000], {flags}', 'ldmxcsr [abs 0x6000]',
                            f'{opcode} xmm0, {rhs}', 'stmxcsr [abs 0x6010]'])
            reference, _, _ = execute(False, cpu='core2duo')
            actual, _, verified = execute(True, True)
            if actual != reference or verified != fast:
                raise RuntimeError((opcode, flags, x, fast, verified))
    print('PASS: inline SSE2 execution, fallback, high lanes and MXCSR', flush=True)
    if not rounds:
        return
    state = initial(300000, 1.25)
    bench.assemble(['addsd xmm0, xmm1', 'mulsd xmm0, xmm2', 'subsd xmm0, xmm1'] * 4)
    reference, _, _ = execute(False, cpu='core2duo')
    samples = {False: [], True: []}
    for i in range(rounds):
        for enabled in ([False, True] if i % 2 == 0 else [True, False]):
            result, ns, verified = execute(enabled)
            if result != reference or verified:
                raise RuntimeError(('SSE2 timing run failed', enabled))
            samples[enabled].extend(ns)
    old, new = (statistics.median(samples[k]) / 1e6 for k in (False, True))
    print(f'300000 iterations, helper {old:.3f} ms, inline {new:.3f} ms, {old/new:.2f}x')


def run(qemu, rounds):
    check_code_invalidation(qemu)
    check_context_flush(qemu)
    check_dispatch_logging(qemu)
    core_cases.integers(compare, qemu, rounds)
    core_cases.strings(compare, qemu, rounds)
    fp_cases.floating_point(compare, qemu, rounds)
    rng = random.Random(106)
    for i, op in enumerate(OPS):
        state = struct.pack('<6Q', *bench.SEED) + rng.randbytes(48)
        # Preserve each result independently, including high XMM and alias cases.
        body = ['movdqa xmm15, xmm0', f'{op} xmm0, xmm1', f'{op} xmm1, xmm1',
                f'{op} xmm15, [abs 0x6040]', 'movdqa xmm2, xmm15']
        compare(qemu, body, state, [op], i % 2)
    compare(qemu, ['movdq2q mm0, xmm0', 'punpcklbw mm0, mm0',
                   'movq2dq xmm0, mm0', 'emms'], bench.pack(bench.SEED), [])
    # Signed product overflow and narrowing at both saturation boundaries.
    edge = struct.pack('<6Q', *bench.SEED) + b'\0\x80'*16 + bytes(16)
    compare(qemu, ['pmaddwd xmm0, xmm1', 'packssdw xmm1, xmm0'], edge, ['pmaddwd','packssdw'])
    for op in ['pshufd', 'pshuflw', 'pshufhw', 'shufpd', 'shufps', 'palignr', 'psrldq', 'pslldq']:
        state = struct.pack('<6Q', *bench.SEED) + rng.randbytes(48)
        controls = ([0, 1, 15, 16, 17, 31, 32, 255, 7] if op in ('palignr', 'psrldq', 'pslldq')
                    else [0, 85, 170, 255, 228, 78, 177, 27, 54])
        if op == 'shufps':
            controls.extend([0x44, 0xee, 0x88, 0xdd, 0x88, 0x4e])
        for i in range(0, len(controls), 3):
            body = ['movdqa xmm15, xmm0']
            for j, src in enumerate(['xmm1', 'xmm1', '[abs 0x6040]']):
                dst = [0, 1, 15][j]
                operand = '' if op in ('psrldq', 'pslldq') else src+', '
                body.append(f'{op} xmm{dst}, {operand}{controls[i+j]}')
            # The middle operation aliases its source. Only splats with
            # that alias or a supported two-input ZIP/UZP use this path.
            direct = op == 'shufps' and (controls[i+1] in (0, 85, 170, 255)
                                         or any(x in (0x44, 0xee, 0x88, 0xdd) for x in controls[i:i+3]))
            compare(qemu, body+['movdqa xmm2, xmm15'], state, [op], selected_shuffle=direct)
    # Reused vector temporaries must observe partial writes, helper
    # results, an overlapping memory source and a new basic block.
    body = ['shufps xmm0, xmm1, 0x1b', 'movss xmm0, xmm2',
            'unpcklps xmm0, xmm1', 'movdqu [abs 0x6040], xmm0',
            'shufps xmm1, [abs 0x6040], 0x88', 'addps xmm0, xmm1',
            'unpckhpd xmm2, xmm0', 'test r8d, r8d', 'jz .join',
            'shufps xmm2, xmm2, 0xff', '.join:', 'unpcklpd xmm0, xmm2']
    for branch in (0, 1):
        regs = bench.SEED.copy()
        regs[4] = branch
        compare(qemu, body, bench.pack(regs),
                ['shufps', 'unpcklps', 'addps', 'unpckhpd', 'unpcklpd'], selected_shuffle=True)
    for op in ('pmovmskb', 'movmskps', 'movmskpd'):
        state = struct.pack('<6Q', *bench.SEED) + rng.randbytes(48)
        compare(qemu, ['movdqa xmm15, xmm2', f'{op} eax, xmm0',
                       f'{op} edx, xmm1', f'{op} r9d, xmm15'], state, [op])
    compare(qemu, ['movdq2q mm0, xmm0', 'pmovmskb eax, mm0', 'emms'], bench.pack(bench.SEED), [])
    # Exercise existing two-input vector constraints adjacent to the new
    # single-input vector-to-integer operation. Both modes must match a
    # scalar oracle even if they share a backend bug.
    state = struct.pack('<6Q', *bench.SEED) + rng.randbytes(48)
    bench.assemble(['paddb xmm0, xmm1', 'pxor xmm0, xmm2', 'pmovmskb eax, xmm0'])
    expected = bytes(((x+y) & 255) ^ z for x,y,z in zip(state[48:64], state[64:80], state[80:96]))
    mask = sum((x >> 7) << i for i,x in enumerate(expected))
    for cpu in ('core2duo', 'core2duo,pt-snow-jit=on'):
        result, _ = bench.oracle(state, qemu=qemu, cpu=cpu)
        if result[48:64] != expected or int.from_bytes(result[:8], 'little') != mask:
            raise RuntimeError(('Vector arithmetic and mask mismatch', cpu))
    mode = 'direct' if SHUFFLE_ENABLED else ('selected' if SELECTED_NEON else 'fallback')
    print(f'PASS: XMM operations, aliases, memory, immediates, XMM15, MMX fallback and {mode} shuffles', flush=True)
    if rounds:
        body = ['paddb xmm0, xmm2', 'pshufb xmm0, xmm1', 'punpckhbw xmm2, xmm0',
                'pavgb xmm2, xmm1'] * 3
        regs = bench.SEED.copy()
        regs[1] = 500000
        stock, native = [], []
        for i in range(rounds):
            a, b = compare(qemu, body, bench.pack(regs), ['pshufb','punpckhbw','pavgb'], i % 2)
            stock.extend(a)
            native.extend(b)
            print('warm samples (ns)', a, b, flush=True)
        a, b = statistics.median(stock), statistics.median(native)
        print(f'500000 iterations: TCG {a/1e6:.2f} ms, Ptolemy {b/1e6:.2f} ms, {a/b:.2f}x')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qemu', type=Path)
    parser.add_argument('--rounds', type=int, default=0)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--fp-only", action="store_true")
    modes.add_argument("--inline-sd", action="store_true")
    args = parser.parse_args()
    os.environ.setdefault('QEMU_DATA', '/Applications/UTM.app/Contents/Resources/qemu')
    qemu = args.qemu.resolve(strict=True)
    with tempfile.TemporaryDirectory(dir=vm_root()) as work:
        os.chdir(work)
        if args.inline_sd:
            check_inline_sd(qemu, args.rounds)
        elif args.fp_only:
            fp_cases.floating_point(compare, qemu, args.rounds)
        else:
            run(qemu, args.rounds)
