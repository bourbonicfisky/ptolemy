"""Time the same x86-64 SSE2 loop under Ptolemy Native and a private QEMU build."""
import argparse
import csv
import os
from pathlib import Path
from statistics import median
import subprocess
import tempfile

from jit import bench
from vm_storage import vm_root


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("qemu", type=Path)
    parser.add_argument("--pairs", type=int, default=6)
    parser.add_argument("--samples", type=Path, help="new CSV file for warm samples")
    args = parser.parse_args()
    if args.pairs < 2 or args.pairs % 2:
        parser.error("use an even number of pairs for balanced ordering")
    native = (args.app / "Contents/MacOS/PtolemyNative").resolve(strict=True)
    qemu = args.qemu.resolve(strict=True)
    os.environ.setdefault("QEMU_DATA", "/Applications/UTM.app/Contents/Resources/qemu")
    rows = []
    output = args.samples.resolve() if args.samples else None
    runs = [[], []]
    with tempfile.TemporaryDirectory(dir=vm_root()) as work:
        os.chdir(work)
        subprocess.run(["nasm", "-f", "bin", "-DHANDOFF", "-DMANDELBROT",
                        "-I", str(bench.HERE) + "/", bench.HERE / "guest.asm",
                        "-o", "boot.img"], check=True)
        boot = Path("boot.img").read_bytes()
        with open("boot.img", "ab") as image:
            image.truncate(1024 * 1024)
        for pair in range(args.pairs):
            for index in (pair % 2, 1 - pair % 2):
                if index == 0:
                    lines = subprocess.check_output([native, "--benchmark"], text=True, timeout=15).splitlines()
                    kernel = bytes.fromhex(lines[0])
                    if len(kernel) != 159 or kernel != boot[1038:1038+len(kernel)]:
                        raise RuntimeError("different x86 instructions in native and QEMU tests")
                    samples = [int(line.split()[1]) for line in lines[1:] if line.startswith("0d8cfcb1 ")]
                else:
                    digest, samples = bench.debug_samples(
                        4, qemu=qemu, cpu="core2duo,pt-snow-jit=on,pt-snow-idle=on")
                    if int.from_bytes(digest, "little") != 0x0d8cfcb1:
                        raise RuntimeError("QEMU checksum mismatch")
                if len(samples) != 5:
                    raise RuntimeError("missing or incorrect samples")
                runs[index].append(median(samples))
                rows.append([pair+1, ("native", qemu.name)[index], *samples])
                print(*rows[-1], flush=True)
    if output:
        with output.open("x", newline="") as handle:
            writer = csv.writer(handle, lineterminator="\n")
            writer.writerow(["pair", "engine", *(f"warm{i}_ns" for i in range(1, 6))])
            writer.writerows(rows)
    a, b = [median(group) / 1e6 for group in runs]
    print(f"Native {a:.4f} ms, QEMU {b:.4f} ms, {b/a:.2f}x on the 256x160 kernel")


if __name__ == "__main__":
    main()
