"""Cooperative bare-metal routine handoff. No installed disk or network."""
import os
from pathlib import Path
import select
import subprocess
import time

from bench import assemble, CASES, HERE, OUTPUT

FRAME = OUTPUT + 8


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


def main():
    programs = [(key, body, "CQHH") for key, body in CASES.items()]
    programs += [
        ('linked', ['cmp rax, rbx', 'jb short low', 'add rax, rdx', 'jmp short start',
                    'low: sub rax, rdx', 'start: mov [rbx+3], rax', 'xor rax, rcx'], 'CQHH'),
        ('unsupported', ['rol rax, 1'], 'UQUU'),
        ('outside RAM', ['mov [rbx+2], rax', 'mov rax, [rbx+256]'], 'FQFF'),
        ('late fault', ['add rbx, r8', 'jmp short start', 'start: mov [rbx], rax',
                        'mov rax, [rbx+190]'], 'CQHF'),
    ]
    for name, body, expected in programs:
        code = assemble(body, linked=name in ('linked', 'late fault'))
        subprocess.run(['nasm', '-DHANDOFF', '-I', str(HERE) + '/', '-f', 'bin',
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


if __name__ == '__main__':
    main()
