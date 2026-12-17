# SPDX-License-Identifier: GPL-2.0-or-later
"""Compare x86 indirect jump dispatch in two private system emulators."""
import argparse
import json
import os
from pathlib import Path
from statistics import median
import struct
import tempfile

from jit import bench, core_cases
from vm_storage import vm_root


def measure(engines, rounds, offset):
    # Map two virtual addresses to the same code. With the 15-bit cache,
    # a 2 MiB offset gives distinct slots and 32 MiB gives the same slot.
    # An even trip count returns through the identity mapping.
    iterations = 2_000_000
    pde = 0x3000 + (offset >> 21) * 8
    bench.assemble([f'mov qword [abs {pde}], 0x83', 'mov rax, cr3', 'mov cr3, rax',
                    'lea rdx, [rel .target]', 'mov rbx, rdx', f'add rbx, {offset}',
                    f'mov eax, {iterations}', '.loop:', 'xchg rdx, rbx', 'jmp rdx',
                    '.target:', 'dec eax', 'jnz .loop'])
    return compare(engines, rounds, iterations, offset)


def four_targets(engines, rounds):
    # Four virtual copies of a single page compete for the same slot.
    # The last trip returns to the identity mapping.
    iterations = 2_000_000
    bench.assemble([f'mov qword [abs {pde}], 0x83' for pde in (0x3080, 0x3100, 0x3180)] +
                   ['mov rax, cr3', 'mov cr3, rax', 'lea rdx, [rel .target]',
                    'mov rbx, rdx', f'mov eax, {iterations}', '.loop:',
                    'add edx, 0x2000000', 'and edx, 0x7ffffff', 'jmp rdx',
                    '.target:', 'dec eax', 'jnz .loop'])
    return compare(engines, rounds, iterations, 0)


def compare(engines, rounds, iterations, offset=None):
    reference = None
    samples = [[], []]
    for run in range(rounds):
        for i in (run % 2, 1 - run % 2):
            result, times = bench.oracle(bench.pack(bench.SEED), qemu=engines[i],
                                         cpu='core2duo,pt-snow-jit=on')
            ax, cx, dx, bx = struct.unpack_from('<4Q', result)
            if offset is None:
                if struct.unpack_from('<Q32xQ', result) != (2, 384):
                    raise RuntimeError('Stale translation after CR3 change')
            elif ax or cx or bx != dx + offset or not 0x7c00 <= dx < 0x7e00:
                raise RuntimeError('Unexpected guest loop state')
            if reference is not None and result != reference:
                raise RuntimeError('Guest state differs between runs')
            reference = result
            samples[i].extend(times)
    base, candidate = [median(s) / iterations for s in samples]
    return dict(iterations=iterations, baseline_ns=base, candidate_ns=candidate,
                ratio=base / candidate, warm_loop_samples_ns=samples)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--rounds', type=int, default=4)
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error('Rounds must be positive')
    engines = [p.resolve(strict=True) for p in (args.baseline, args.candidate)]
    os.environ.setdefault('QEMU_DATA', '/Applications/UTM.app/Contents/Resources/qemu')
    with tempfile.TemporaryDirectory(dir=vm_root()) as work:
        os.chdir(work)
        results = {name: measure(engines, args.rounds, mib << 20)
                   for name, mib in [('single', 0), ('distinct', 2), ('collision', 32)]}
        results['four_targets'] = four_targets(engines, args.rounds)
        core_cases.assemble_context_flush()
        results['remap'] = compare(engines, args.rounds, 256)
        print(json.dumps(results, indent=2))
