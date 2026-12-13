#!/bin/sh
set -eu
cd "$(dirname "$0")"
src=$PWD
if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ "$1" != --in-process ] && [ "$1" != --retry ] && [ "$1" != --steady ] && [ "$1" != --cpu ]; }; then
    echo "Usage: sh test-jit.sh [--in-process|--retry|--steady|--cpu]" >&2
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

contents="${UTM_APP:-/Applications/UTM.app}/Contents"
f="$contents/Frameworks"
export QEMU_DATA="$contents/Resources/qemu"
work=$(python3 -B vm_storage.py)
trap 'rm -rf "$work"' EXIT
export TMPDIR="$work/" TMP="$work" TEMP="$work"
build_runner() {
    clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror jit/translate.c jit/cache.c "$1" -o "$2"
}
build_runner jit/run.c "$work/jit"
build_runner jit/test_cache.c "$work/test-cache"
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
