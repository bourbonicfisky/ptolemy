#!/bin/sh
# Local test adapter for UTM's QEMU 10.0.2 framework. Its C ABI is version dependent.
set -eu
cd "$(dirname "$0")"
contents="${UTM_APP:-/Applications/UTM.app}/Contents"
frameworks="$contents/Frameworks"
tmp=$(python3 -B "./vm_storage.py")
trap 'rm -rf "$tmp"' EXIT
export TMPDIR="$tmp/" TMP="$tmp" TEMP="$tmp" PT_VM_ROOT="$tmp"
echo "VM workspace $tmp" >&2
export QEMU="$tmp/qemu-system-x86_64"
export QEMU_DATA="$contents/Resources/qemu"
clang utm-main.c "$frameworks/qemu-x86_64-softmmu.framework/qemu-x86_64-softmmu" \
    -Wl,-rpath,"$frameworks" -o "$QEMU"
"$QEMU" --version
python3 probe.py
python3 -B test-hardware.py
clang -O2 -Wall -Werror test_display.c -o "$tmp/test-display"
"$tmp/test-display"
swiftc -O -module-cache-path "$tmp/swift-cache" GuestDisplay.swift -o "$tmp/display"
"$tmp/display" --geometry-test
