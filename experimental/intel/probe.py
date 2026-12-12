"""Boot a disposable Core 2 Duo guest using a standalone QEMU executable."""
import os
from pathlib import Path
import subprocess
import tempfile
from vm_storage import vm_root


def main():
    qemu = os.environ.get("QEMU", "qemu-system-x86_64")
    with tempfile.TemporaryDirectory(dir=vm_root()) as work:
        os.environ.update(TMPDIR=work + os.sep, TMP=work, TEMP=work)
        print(f"CPU probe workspace {work}", flush=True)
        disk = Path(work) / "probe.img"
        subprocess.run(["nasm", "-f", "bin", Path(__file__).with_name("probe.asm"),
                        "-o", disk], check=True)
        with disk.open("ab") as image:
            image.truncate(1024 * 1024)
        for cores, expected in [(2, 33), (1, 35)]:
            # isa-debug-exit returns (guest value << 1) | 1.
            result = subprocess.run([
                qemu, *(["-L", os.environ["QEMU_DATA"]] if "QEMU_DATA" in os.environ else []),
                "-machine", "q35,accel=tcg", "-cpu", "core2duo",
                "-smp", f"sockets=1,cores={cores},threads=1", "-m", "2048",
                "-nodefaults", "-display", "none", "-nic", "none",
                "-drive", "if=ide,format=raw,file=probe.img,snapshot=on",
                "-device", "isa-debug-exit,iobase=0xf4,iosize=1",
                "-debugcon", "stdio", "-no-reboot"
            ], cwd=work, stdout=subprocess.PIPE, timeout=30)
            marker = b"PASS:" if cores == 2 else b"FAIL:"
            if result.returncode != expected or not result.stdout.startswith(marker):
                raise SystemExit(f"{cores} core(s): exit {result.returncode}, {result.stdout!r}")
            print(result.stdout.decode().strip() if cores == 2 else "PASS: single-core control rejected")


if __name__ == "__main__":
    main()
