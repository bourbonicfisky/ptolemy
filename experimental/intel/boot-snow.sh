#!/bin/sh
# Disposable boot diagnostic for a trusted Snow Leopard installer.
set -eu
if [ "$#" -ne 1 ] || [ ! -f "$1" ]; then
    echo "Usage: sh boot-snow.sh /path/to/installer.dmg" >&2
    exit 2
fi
case "$1" in
    *.dmg) fmt=dmg ;;
    *.iso|*.cdr) fmt=raw ;;
    *) exit 2 ;;
esac
disc=$(printf '%s' "$1" | sed 's/,/,,/g')
src=$(dirname "$0")
contents="${UTM_APP:-/Applications/UTM.app}/Contents"
f="$contents/Frameworks"
data="$contents/Resources/qemu"
tmp=$(python3 -B "$src/vm_storage.py")
trap 'rm -rf "$tmp"' EXIT
export TMPDIR="$tmp/" TMP="$tmp" TEMP="$tmp" PT_VM_ROOT="$tmp"
echo "VM workspace $tmp" >&2
mkdir "$tmp/esp"
if [ -n "${PT_NEW_DISK_GIB:-}" ]; then
    clang "$src/utm-img.c" -Wl,-rpath,"$f" -o "$tmp/qemu-img"
fi
if [ "${PT_WINDOW:-0}" = 1 ]; then
    swiftc -O -module-cache-path "$tmp/swift-cache" "$src/GuestDisplay.swift" -o "$tmp/display"
fi
clang "$src/utm-main.c" "$f/qemu-x86_64-softmmu.framework/qemu-x86_64-softmmu" \
    -Wl,-rpath,"$f" -o "$tmp/qemu"
for unit in console hfs; do
    clang --target=x86_64-pc-windows-msvc -ffreestanding -mno-red-zone -O2 -Wall \
        -c "$src/$unit.c" -o "$tmp/$unit.obj"
done
lld-link /subsystem:efi_boot_service_driver /entry:entry /nodefaultlib \
    "/out:$tmp/esp/pt.efi" "$tmp/console.obj" "$tmp/hfs.obj"
cp "$data/edk2-i386-vars.fd" "$tmp/vars.fd"
code="$data/edk2-x86_64-code.fd"
if [ "${PT_STOCK_OVMF:-0}" != 1 ]; then
    python3 "$src/relocate.py" "$code" "$tmp/relocated.fd"
    code="$tmp/relocated.fd"
fi
printf '%s\r\n' 'if exist fs0:\pt.efi then' 'load -nc fs0:\pt.efi' \
    'else' 'load -nc fs1:\pt.efi' 'endif' 'map -r' 'memmap' \
    'fs0:\System\Library\CoreServices\boot.efi -v arch=x86_64 serial=3 debug=0x108 keepsyms=1 idlehalt=0 io=0x4' \
    'echo %lasterror%' 'reset -s' > "$tmp/esp/startup.nsh"
python3 "$src/kernel-probe.py" "$tmp/qemu" -L "$data" -machine q35,accel=tcg -cpu core2duo \
    -global ICH9-LPC.disable_s3=1 -smbios 'type=1,manufacturer=Apple,product=MacPro3,,1' \
    -m "${PT_RAM_MB:-4096}" -smp 2 -display none -nic none -no-reboot \
    -device pci-ohci,id=usb -device usb-kbd,bus=usb.0 -device usb-tablet,bus=usb.0 \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=qcow2,file=$tmp/vars.fd" \
    -drive "if=virtio,format=raw,readonly=on,file=fat:$tmp/esp" \
    -drive "if=ide,media=cdrom,format=$fmt,readonly=on,file=$disc" \
    -qmp stdio -debugcon "file:$tmp/trace" -serial "file:$tmp/serial"
