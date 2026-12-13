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
if [ "${PT_TEST_NAT:-0}" = 1 ]; then python3 -B test-nat.py; fi
clang -O2 -Wall -Werror test_display.c -o "$tmp/test-display"
"$tmp/test-display"
swiftc -O -module-cache-path "$tmp/swift-cache" GuestDisplay.swift -o "$tmp/display"
"$tmp/display" --geometry-test
"$tmp/display" --reference-test
python3 -B -m unittest test_kernel_probe test_devices
python3 - "$tmp" <<'PY'
from pathlib import Path
import sys
directory = Path(sys.argv[1])
(directory / 'offset').write_text('4096')
(directory / 'guest.ram').write_bytes(bytes(4096) + b'\x00\x00\xff\x00' * (1024 * 768))
PY
PT_SHARED_TEST=1 PT_CHECK_RED=1 "$tmp/display" "$tmp"
if "$tmp/display" --metal-test; then
    echo "Host GPU check passed"
else
    result=$?
    if [ "$result" -ne 77 ] || [ "${PT_REQUIRE_METAL:-0}" = 1 ]; then exit "$result"; fi
    echo "SKIP: no host Metal device"
fi
