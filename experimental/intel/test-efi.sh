#!/bin/sh
set -eu
if [ "$#" -ne 1 ] || [ ! -f "$1" ]; then
    echo "Usage: sh test-efi.sh installer.{cdr,iso,dmg}" >&2
    exit 2
fi
case "$1" in
    *.dmg) fmt=dmg ;;
    *.iso|*.cdr) fmt=raw ;;
    *) echo 'Unsupported extension' >&2; exit 2 ;;
esac
disc=$(printf '%s' "$1" | sed 's/,/,,/g')
src=$(dirname "$0")
. "$src/display-mode.sh"
echo "Requested GOP mode $resolution" >&2
contents="${UTM_APP:-/Applications/UTM.app}/Contents"
f="$contents/Frameworks"
data="$contents/Resources/qemu"
tmp=$(python3 -B "$src/vm_storage.py")
trap 'rm -rf "$tmp"' EXIT
export TMPDIR="$tmp/" TMP="$tmp" TEMP="$tmp" PT_VM_ROOT="$tmp"
echo "VM workspace $tmp" >&2
mkdir -p "$tmp/esp/EFI/BOOT"
clang "$src/utm-main.c" "$f/qemu-x86_64-softmmu.framework/qemu-x86_64-softmmu" \
    -Wl,-rpath,"$f" -o "$tmp/qemu"
clang --target=x86_64-pc-windows-msvc -ffreestanding -mno-red-zone -O2 -Wall "-DPT_WIDTH=$width" "-DPT_HEIGHT=$height" \
    -c "$src/efi-probe.c" -o "$tmp/probe.obj"
lld-link /subsystem:efi_application /entry:entry /nodefaultlib \
    "/out:$tmp/esp/EFI/BOOT/BOOTX64.EFI" "$tmp/probe.obj"
cp "$data/edk2-i386-vars.fd" "$tmp/vars.fd"
case "${PT_VIDEO:-std}" in
    std) set -- ;;
    ramfb) set -- -vga none -device ramfb ;;
    *) echo "Unsupported PT_VIDEO" >&2; exit 2 ;;
esac
python3 - "$tmp/qemu" "$@" -L "$data" -machine q35,accel=tcg -cpu core2duo \
    -m 2048 -smp sockets=1,cores=2,threads=1 -display none -nic none -no-reboot \
    -drive "if=pflash,format=raw,readonly=on,file=$data/edk2-x86_64-code.fd" \
    -drive "if=pflash,format=qcow2,file=$tmp/vars.fd" \
    -drive "if=virtio,format=raw,readonly=on,file=fat:$tmp/esp" \
    -drive "if=ide,media=cdrom,format=$fmt,readonly=on,file=$disc" \
    -device isa-debug-exit,iobase=0xf4,iosize=1 -debugcon stdio <<'PY'
import subprocess, sys
result = subprocess.run(sys.argv[1:], stdout=subprocess.PIPE, timeout=45)
print(result.stdout.decode(errors="replace"), end="")
if result.returncode != 33 or result.stdout.count(b"PASS:") != 2:
    raise SystemExit(f"EFI test failed (QEMU exit {result.returncode})")
PY
