# SPDX-License-Identifier: GPL-2.0-or-later
"""Compare packed SSE arithmetic or lane permutations in two Snow Leopard engines."""
import argparse
import json
import os
from pathlib import Path
from statistics import median
import struct
import tempfile

from jit import bench
from vm_storage import vm_root


def measure(engines, rounds, suffix, sparse):
    fmt, lanes = ('f', 4) if suffix == 'ps' else ('d', 2)

    def vector(x):
        values = [x, -0.0] * (lanes // 2) if sparse else [x] * lanes
        return struct.pack('<' + fmt * lanes, *values)

    iterations = 200_000
    state = struct.pack('<6Q', bench.SEED[0], iterations, *bench.SEED[2:])
    state += vector(1.25) + vector(0.1) + vector(1.0000001)
    # Prime inexact even when the other lanes produce exact zeros.
    loop = [f'add{suffix} xmm0, xmm1', f'mul{suffix} xmm0, xmm2',
            f'sub{suffix} xmm0, xmm1'] * 4
    bench.assemble(['mov dword [abs 0x6000], 0x1fa0', 'ldmxcsr [abs 0x6000]',
                    'start:', *loop], linked=True)
    return compare(engines, rounds, iterations, state, loop, suffix)


def shuffle(engines, rounds, case):
    iterations = 200_000
    state = bench.pack([bench.SEED[0], iterations, *bench.SEED[2:]])
    loop = {
        'broadcast': ['shufps xmm0, xmm0, 0x55', 'shufps xmm1, xmm1, 0xaa',
                      'shufps xmm2, xmm2, 0xff'],
        'transpose': ['unpcklps xmm0, xmm1', 'unpckhps xmm2, xmm1',
                      'shufps xmm0, xmm2, 0x44', 'shufps xmm2, xmm0, 0xee'],
        'mixed': ['shufps xmm0, xmm2, 0x1b', 'unpcklpd xmm1, xmm0',
                  'shufps xmm2, xmm1, 0xdd', 'unpckhpd xmm0, xmm2'],
    }[case]
    loop *= 12 // len(loop)
    bench.assemble(loop)
    return compare(engines, rounds, iterations, state, loop, case, new_ops=True)


def compare(engines, rounds, iterations, state, loop, label, new_ops=False):
    reference, _ = bench.oracle(state, qemu=engines[0])
    samples = [[], []]
    for run in range(rounds):
        for i in (run % 2, 1 - run % 2):
            with tempfile.TemporaryFile() as log:
                result, times = bench.oracle(state, qemu=engines[i],
                                             cpu='core2duo,pt-snow-jit=on', stderr=log)
                log.seek(0)
                actual = {line.split()[-1].decode().lower() for line in log
                          if line.startswith(b'pt-jit translated ')}
                expected = {op.split()[0] for op in loop}
                if actual != expected and not (new_ops and i == 0 and not actual):
                    raise RuntimeError(f'Unexpected translation set {actual}')
            if result != reference:
                raise RuntimeError(f'{label} guest state differs from TCG')
            samples[i].extend(times)
    base, candidate = [median(s) / 1e6 for s in samples]
    return dict(iterations=iterations, baseline_ms=base, candidate_ms=candidate,
                ratio=base / candidate, warm_loop_samples_ns=samples)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--rounds', type=int, default=4)
    parser.add_argument('--shuffle', action='store_true',
                        help='compare permutations with an engine predating their acceleration')
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error('Rounds must be positive')
    engines = [p.resolve(strict=True) for p in (args.baseline, args.candidate)]
    os.environ.setdefault('QEMU_DATA', '/Applications/UTM.app/Contents/Resources/qemu')
    with tempfile.TemporaryDirectory(dir=vm_root()) as work:
        os.chdir(work)
        if args.shuffle:
            results = {case: shuffle(engines, args.rounds, case)
                       for case in ('broadcast', 'transpose', 'mixed')}
        else:
            results = {suffix + '-' + case: measure(engines, args.rounds, suffix, sparse)
                       for suffix in ('ps', 'pd')
                       for case, sparse in [('dense', False), ('sparse', True)]}
        print(json.dumps(results, indent=2))
