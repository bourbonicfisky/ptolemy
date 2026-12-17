#!/bin/sh
set -eu
cd "$(dirname "$0")"
src=$PWD
if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ "$1" != --in-process ] && [ "$1" != --retry ] && [ "$1" != --steady ] && [ "$1" != --cpu ] && [ "$1" != --native ]; }; then
    echo "Usage: sh test-jit.sh [--in-process|--retry|--steady|--cpu|--native]" >&2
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
if [ "${1:-}" = --native ]; then
    # No external emulator, firmware, guest media or assembler.
    clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
        jit/x86-mmu.c jit/test-x86-mmu.c -o "$work/test-mmu"
    "$work/test-mmu"
    clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
        jit/x86-mmu.c jit/x86-interp.c jit/test-x86-interp.c -o "$work/test-interp"
    "$work/test-interp"
    clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
        jit/x86-mmu.c jit/x86-system.c jit/xnu-image.c jit/test-x86-system.c -o "$work/test-system"
    "$work/test-system"
    clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
        jit/x86-mmu.c jit/x86-system.c jit/x86-dbt.c jit/test-x86-dbt.c -o "$work/test-dbt"
    "$work/test-dbt"
    clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
        -I../../include ../../src/platform.c ../../src/hid.c ../../src/ohci.c \
        jit/x86-ahci.c -lsqlite3 jit/test-x86-ahci.c -o "$work/test-ahci"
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
    exit 0
fi
contents="${UTM_APP:-/Applications/UTM.app}/Contents"
f="$contents/Frameworks"
export QEMU_DATA="$contents/Resources/qemu"
build_runner() {
    clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror jit/translate.c jit/cache.c "$1" -o "$2"
}
build_runner jit/run.c "$work/jit"
build_runner jit/test_cache.c "$work/test-cache"
clang -arch arm64 -O2 -Wall -Wextra -Werror jit/test-neon.c -o "$work/test-neon"
"$work/test-neon"
"$work/test-cache"
clang -arch arm64 utm-main.c "$f/qemu-x86_64-softmmu.framework/qemu-x86_64-softmmu" \
    -Wl,-rpath,"$f" -o "$work/qemu"
cd "$work"
file ./jit ./qemu
./qemu --version
if [ "${1:-}" = --cpu ]; then
    python3 -B "$src/jit/cpu.py"
    exit 0
fi
if [ "${1:-}" = --steady ]; then
    python3 -B "$src/jit/steady.py"
    exit 0
fi
if [ "${1:-}" = --retry ]; then
    PYTHONPATH="$src/jit" python3 -B -c 'from batch import check_retry; check_retry()'
    exit 0
fi
if [ "${1:-}" = --in-process ]; then
    python3 -B "$src/jit/in_process.py"
    exit 0
fi
python3 -B "$src/jit/test_function_flags.py"
python3 -B "$src/jit/test_dispatch.py"
python3 -B "$src/jit/test_batch.py"
python3 -B "$src/jit/test_stack.py"
python3 -B "$src/jit/handoff.py"
python3 -B "$src/jit/test_frame_delta.py"
python3 -B "$src/jit/soak.py"
python3 -B "$src/jit/batch.py"
python3 -B "$src/jit/steady.py"
python3 -B "$src/jit/in_process.py"
python3 -B "$src/jit/cpu.py"
python3 -B "$src/jit/bench.py"
