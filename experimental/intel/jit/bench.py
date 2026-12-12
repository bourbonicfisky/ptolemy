"""Compare the same register-only x86 loop under ARM64 translation and QEMU TCG."""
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
CASES = {
    'dependent': ['add rax, rbx', 'xor rax, rdx', 'sub rax, r8', 'add rax, rcx'] * 3,
    'parallel': ['add rax, rdx', 'sub rbx, r9', 'xor r8, rcx'] * 4,
    'mixed': ['mov r9d, eax', 'add rax, r8', 'or r9, rbx', 'xor edx, r9d',
              'sub r8d, ecx', 'and rbx, rax', 'add rdx, rbx', 'xor rax, rdx'] * 2,
}


def assemble(body):
    Path('loop.asm').write_text('\n'.join(['bits 64', 'start:', *body, 'sub rcx, 1', 'jnz start']))
    subprocess.run(['nasm', '-f', 'bin', 'loop.asm', '-o', 'loop.bin'], check=True)
    return Path('loop.bin').read_bytes()


def native(state, code):
    result = subprocess.run(['./jit'], input=state + code, stdout=subprocess.PIPE,
                            timeout=15, check=True).stdout
    return result[-48:], list(map(int, result[:-48].splitlines()))


def oracle(state):
    Path('initial.bin').write_bytes(state)
    subprocess.run(['nasm', '-f', 'bin', HERE / 'guest.asm', '-o', 'boot.img'], check=True)
    with open('boot.img', 'ab') as image:
        image.truncate(1024 * 1024)
    args = ['./qemu', '-L', os.environ['QEMU_DATA'], '-machine', 'q35,accel=tcg',
            '-cpu', 'core2duo', '-m', '64', '-smp', '1', '-nodefaults',
            '-display', 'none', '-nic', 'none', '-no-reboot',
            '-drive', 'if=ide,format=raw,file=boot.img,readonly=off,snapshot=on',
            '-device', 'isa-debug-exit,iobase=0xf4,iosize=1', '-debugcon', 'stdio']
    with subprocess.Popen(args, stdout=subprocess.PIPE, bufsize=0) as guest:
        try:
            stamps = []
            for _ in range(7):
                if not select.select([guest.stdout], [], [], 15)[0] or guest.stdout.read(1) != b'T':
                    raise RuntimeError('missing QEMU timing marker')
                stamps.append(time.perf_counter_ns())
            result, _ = guest.communicate(timeout=5)
            if guest.returncode != 33 or len(result) != 48:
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
        state = struct.pack('<6Q', *regs)
        actual, _ = native(state, code)
        if i % 8 == 0 and oracle(state)[0] != actual:
            raise RuntimeError(f'QEMU mismatch in random case {i}')
        while regs[1]:
            for op, d, s, names in ops:
                a, b = regs[d], regs[s]
                regs[d] = {'add': a+b, 'sub': a-b, 'xor': a^b, 'or': a|b, 'and': a&b,
                           'mov': b}[op] & (MASK if names is REGS else 0xffffffff)
            regs[1] -= 1
        if actual != struct.pack('<6Q', *regs):
            raise RuntimeError(f'random case {i} failed')
    # Truncation, memory operand, counter overwrite, invalid opcode, bad branch.
    for bad in ('48', '4801034883e90175f7', '4889c14883e90175f7',
                '48ffd84883e90175f7', '4801d84883e90175f8'):
        if subprocess.run(['./jit'], input=struct.pack('<6Q', *SEED) + bytes.fromhex(bad),
                          timeout=2).returncode != 2:
            raise RuntimeError(f'accepted invalid loop {bad}')
    for invalid_count in (0, 100_000_001):
        invalid = SEED.copy()
        invalid[1] = invalid_count
        if subprocess.run(['./jit'], input=struct.pack('<6Q', *invalid) + code,
                          timeout=2).returncode != 2:
            raise RuntimeError('invalid counter accepted')
    print('PASS: 64 reference cases, 8 also checked in QEMU, 7 rejections', flush=True)


def main():
    check()
    for name, body in CASES.items():
        code = assemble(body)
        for iterations in (1, 31, 20_000_000):
            regs = SEED.copy()
            regs[1] = iterations
            state = struct.pack('<6Q', *regs)
            actual, jit = native(state, code)
            expected, tcg = oracle(state)
            if expected != actual:
                raise RuntimeError((name, iterations, actual.hex(), expected.hex()))
        print(f'{name}: PASS x3, {len(body)+2} instructions/loop, {iterations} iterations')
        j, q = statistics.median(jit), statistics.median(tcg)
        print(f'  JIT {j/1e6:.2f} ms, TCG {q/1e6:.2f} ms, TCG/JIT {q/j:.2f}x', flush=True)
        print('  samples (ns)', jit, tcg, flush=True)


if __name__ == '__main__':
    main()
