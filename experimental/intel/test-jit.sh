#!/bin/sh
set -eu
cd "$(dirname "$0")"
if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ "$1" != --native ]; }; then
    echo "Usage: sh test-jit.sh [--native]" >&2
    exit 2
fi
case "$(uname -s):$(uname -m)" in
    Darwin:arm64) ;;
    *) echo "Run in a native Apple silicon macOS shell" >&2; exit 1 ;;
esac
# Apple Clang selects the local CPU. Use apple-m1 for a baseline build.
cpu=${PT_JIT_CPU:-native}
case "$cpu" in
    native|apple-m1) ;;
    *) echo "PT_JIT_CPU must be native or apple-m1" >&2; exit 1 ;;
esac
clang -arch arm64 -mcpu="$cpu" -### -x c -c /dev/null 2>&1 |
    sed -n 's/.*"-target-cpu" "\([^"]*\)".*/JIT host CPU target = \1/p'

work=$(python3 -B vm_storage.py)
trap 'rm -rf "$work"' EXIT
export TMPDIR="$work/" TMP="$work" TEMP="$work"
# No external emulator, firmware, guest media or assembler.
clang -arch arm64 -O2 -Wall -Wextra -Werror jit/snow-bridge.c jit/test-snow-bridge.c -o "$work/test-sharing"
"$work/test-sharing"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror jit/test-snow-pause.c -o "$work/test-pause"
"$work/test-pause"
if [ -n "${PT_TEST_DESKTOP:-}" ]; then
    clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror -fobjc-arc -I../../include \
        jit/test-snow-window.m jit/snow-bridge.c ../../src/hid.c ../../src/platform.c \
        -framework AppKit -o "$work/test-window"
    "$work/test-window"
fi
clang -arch arm64 -O2 -Wall -Wextra -Werror -fobjc-arc jit/test-snow-drop.m -framework Foundation -o "$work/test-drop"
"$work/test-drop"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror -Wno-nonportable-include-path -iquote ../../include \
    jit/test-snow-media.c ../../src/ohci.c ../../src/hid.c ../../src/usb_msc.c ../../src/scsi.c ../../src/block.c \
    ../../src/platform.c -o "$work/test-snow-media"
"$work/test-snow-media"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror -I../../include jit/test-snow-net.c \
    ../../src/net_user.c ../../src/ohci.c ../../src/hid.c ../../src/platform.c -o "$work/test-net"
"$work/test-net"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
    jit/x86-mmu.c jit/test-x86-mmu.c -o "$work/test-mmu"
"$work/test-mmu"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
    jit/x86-mmu.c jit/x86-interp.c jit/test-x86-interp.c -o "$work/test-interp"
"$work/test-interp"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
    jit/x86-mmu.c jit/x86-system.c jit/xnu-image.c jit/test-x86-system.c -o "$work/test-system"
"$work/test-system"
if [ -n "${PT_TEST_DESKTOP:-}" ]; then
    clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_SNOW_BRIDGE \
        jit/snow-bridge.c jit/x86-mmu.c jit/x86-system.c jit/xnu-image.c jit/test-x86-system.c \
        -o "$work/test-system-sharing"
    "$work/test-system-sharing"
fi
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_X86_HVF -framework Hypervisor \
    jit/x86-mmu.c jit/x86-system.c jit/x86-dbt.c jit/test-x86-dbt.c -o "$work/test-dbt"
codesign -s - -f --entitlements ../../epicycle/hv.entitlements "$work/test-dbt"
"$work/test-dbt"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
    -I../../include ../../src/platform.c ../../src/hid.c ../../src/ohci.c \
    -DPT_AHCI_TEST jit/x86-ahci.c -lsqlite3 jit/test-x86-ahci.c -o "$work/test-ahci"
(cd "$work"; ./test-ahci)
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_HVF_TEST \
    jit/test-hvf-link.c jit/hvf-link.c jit/hvf-watch.c jit/translate.c jit/x86-mmu.c -o "$work/test-link"
"$work/test-link"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_HVF_TEST \
    jit/hvf-sse.c jit/test-hvf-sse.c -o "$work/test-sse"
"$work/test-sse"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_HVF_TEST \
    -framework Hypervisor jit/hvf-pages.c jit/hvf-link.c jit/hvf-watch.c jit/translate.c jit/x86-mmu.c jit/x86-interp.c -o "$work/hvf-pages"
codesign -s - -f --entitlements ../../epicycle/hv.entitlements "$work/hvf-pages"
"$work/hvf-pages"
