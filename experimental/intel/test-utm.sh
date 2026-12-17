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
python3 -B test-optics.py
if [ "${PT_SNOW_JIT:-0}" = 1 ]; then
    python3 -B test-snow-jit.py "${PT_OPTICS_QEMU:?Set PT_OPTICS_QEMU for JIT tests}"
fi
if [ "${PT_SNOW_IDLE:-0}" = 1 ]; then
    python3 -B test-snow-idle.py "${PT_OPTICS_QEMU:?Set PT_OPTICS_QEMU for idle tests}" --data "$QEMU_DATA"
fi
if [ -n "${PT_OPTICS_QEMU:-}" ]; then
    python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --data "$QEMU_DATA"
    python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --data "$QEMU_DATA" --x1600
    python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --data "$QEMU_DATA" --check-permissions
    python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --data "$QEMU_DATA" --primary
fi
for mode in 1024x768 1280x800 1600x900 1920x1080; do
    clang -O2 -Wall -Werror -Wno-unused-function "-DPT_WIDTH=${mode%x*}" "-DPT_HEIGHT=${mode#*x}" \
        optics/test-efi-x1600.c -o "$tmp/test-efi-x1600"
    "$tmp/test-efi-x1600"
done
op=../../src/optics
clang -O2 -Wall -Werror -I"$op" -I../../include optics/test-r500.c "$op/r300_state.c" \
    "$op/foundation/pm4.c" "$op/foundation/shader_decode.c" "$op/foundation/shader_eval.c" \
    "$op/foundation/shader_msl.c" -o "$tmp/test-r500"
"$tmp/test-r500" "$tmp/desktop.fixture"
sh optics/build.sh "$tmp/test-r500-packets" packets
"$tmp/test-r500-packets"
clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
    -Wall -Werror -O2 -lSystem -framework Cocoa -framework OpenGL -lobjc \
    guest-gpu.m guest-start.s -o "$tmp/guest-gpu"
clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
    -Wall -Werror -O2 -lSystem -framework Cocoa -lobjc \
    guest-apps.m guest-start.s -o "$tmp/guest-apps"
otool -l "$tmp/guest-apps" | grep -q LC_UNIXTHREAD
clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
    -Wall -Werror -O2 -lSystem -msse2 -ffp-contract=off \
    guest-fp.c guest-start.s -o "$tmp/guest-fp"
otool -l "$tmp/guest-fp" | grep -q LC_UNIXTHREAD
python3 -B test-hardware.py
if [ "${PT_TEST_NAT:-0}" = 1 ]; then python3 -B test-nat.py; fi
for profile in CLOCK_ONLY TEST_IDENTITY; do
    clang -O2 -Wall -Werror -Wno-unused-function -fshort-wchar -D"$profile" test_platform.c -o "$tmp/test-platform"
    "$tmp/test-platform"
done
clang -O2 -Wall -Werror test_display.c -o "$tmp/test-display"
"$tmp/test-display"
swiftc -O -module-cache-path "$tmp/swift-cache" GuestDisplay.swift -o "$tmp/display"
"$tmp/display" --geometry-test
for mode in 1024x768 1280x800 1600x900 1920x1080; do
    PT_RESOLUTION="$mode" "$tmp/display" --pointer-test
done
PT_CLIPBOARD=1 "$tmp/display" --exchange-test
"$tmp/display" --reference-test
python3 -B test-gl-overlay.py "$tmp/display"
python3 -B -m unittest test_optics_boot test_snow_exchange test_kernel_probe test_devices test_guest_web test_gl_parity
python3 - "$tmp" <<'PY'
from pathlib import Path
import sys
directory = Path(sys.argv[1])
(directory / 'offset').write_text('4096')
(directory / 'guest.ram').write_bytes(bytes(4096) + b'\x00\x00\xff\x00' * (1024 * 768))
PY
PT_SHARED_TEST=1 PT_CHECK_RED=1 "$tmp/display" "$tmp"
clang -Wall -Werror -O2 test-gl-primitives.c -o "$tmp/gl-primitives"
"$tmp/gl-primitives"
clang -Wall -Werror -O2 test-gl-bands.c -o "$tmp/gl-bands"
"$tmp/gl-bands"
clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
    -Wall -Werror -O2 -lSystem -framework Cocoa -framework OpenGL -lobjc -DPT_SHAPES \
    guest-window.m guest-start.s -o "$tmp/guest-shapes"
clang -Wall -Werror -O2 test-gl-runs.c -o "$tmp/gl-runs"
"$tmp/gl-runs"
clang -arch x86_64 -mmacosx-version-min=10.6 -dynamiclib -Wall -Werror -O2 -framework OpenGL \
    -DPT_GL_PORT=50000 gl-library.c -o "$tmp/pt.dylib"
otool -l "$tmp/pt.dylib" | grep -q 'sectname __interpose'
clang -Wall -Werror -O2 -fobjc-arc -framework Metal -framework AppKit gl-host.m -o "$tmp/gl-host"
"$tmp/gl-host" --reference
"$tmp/gl-host" --check-bounds
python3 -B test-gl-wire.py "$tmp/gl-host"
unavailable=0
check_metal() {
    if "$@"; then return 0; else result=$?; fi
    if [ "$result" -ne 77 ]; then exit "$result"; fi
    echo "SKIP: no Metal device for $*"
    unavailable=1
}
swiftc -module-cache-path "$tmp/swift-cache" optics/test-desktop.swift -o "$tmp/test-desktop"
check_metal "$tmp/test-desktop" "$tmp/desktop.fixture"
check_metal "$tmp/display" --metal-test
check_metal python3 -B test-optics.py --metal
if [ -n "${PT_OPTICS_QEMU:-}" ]; then
    check_metal python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --data "$QEMU_DATA" --metal
    check_metal python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --data "$QEMU_DATA" --x1600 --metal
    check_metal python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --data "$QEMU_DATA" --primary --metal
fi
check_metal python3 -B test-gl-overlay.py "$tmp/display" --metal
if "$tmp/gl-host"; then
    python3 -B test-gl-wire.py "$tmp/gl-host" --metal
else
    result=$?
    if [ "$result" -ne 77 ]; then exit "$result"; fi
    echo "SKIP: Metal bridge and wire tests have no host Metal device"
    unavailable=1
fi
if [ "$unavailable" = 1 ] && [ "${PT_REQUIRE_METAL:-0}" = 1 ]; then exit 77; fi
