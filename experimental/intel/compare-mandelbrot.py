"""Alternate two private emulators on an identical bare-metal SSE2 image."""
import argparse
import os
from pathlib import Path
from statistics import median
import subprocess
import tempfile

from jit import bench
from vm_storage import vm_root


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('emulators', type=Path, nargs=2)
    parser.add_argument('--pairs', type=int, default=4)
    args = parser.parse_args()
    if args.pairs < 2 or args.pairs % 2:
        parser.error('use a positive even number of pairs for balanced ordering')
    binaries = [p.resolve(strict=True) for p in args.emulators]
    os.environ.setdefault('QEMU_DATA', '/Applications/UTM.app/Contents/Resources/qemu')
    runs = [[], []]
    with tempfile.TemporaryDirectory(dir=vm_root()) as work:
        os.chdir(work)
        subprocess.run(['nasm', '-f', 'bin', '-DHANDOFF', '-DMANDELBROT',
                        '-I', str(bench.HERE) + '/', bench.HERE / 'guest.asm',
                        '-o', 'boot.img'], check=True)
        with open('boot.img', 'ab') as image:
            image.truncate(1024 * 1024)
        for pair in range(args.pairs):
            for index in (pair % 2, 1 - pair % 2):
                binary = binaries[index]
                digest, samples = bench.debug_samples(
                    4, qemu=binary, cpu='core2duo,pt-snow-jit=on,pt-snow-idle=on')
                if int.from_bytes(digest, 'little') != 0x0d8cfcb1:
                    raise RuntimeError('Mandelbrot hash mismatch')
                runs[index].append(median(samples))
                print(pair + 1, index, binary.name, *samples, flush=True)
    a, b = [median(group) / 1e6 for group in runs]
    wins = sum(y < x for x, y in zip(*runs))
    print(f'Second emulator faster in {wins}/{args.pairs} pairs')
    print(f'Median of boot medians {a:.3f} / {b:.3f} ms, {a/b:.3f}x')


if __name__ == '__main__':
    main()
