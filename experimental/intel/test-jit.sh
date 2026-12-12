#!/bin/sh
set -eu
cd "$(dirname "$0")"
src=$PWD
contents="${UTM_APP:-/Applications/UTM.app}/Contents"
f="$contents/Frameworks"
export QEMU_DATA="$contents/Resources/qemu"
work=$(python3 -B vm_storage.py)
trap 'rm -rf "$work"' EXIT
export TMPDIR="$work/" TMP="$work" TEMP="$work"
clang -O2 -Wall -Wextra -Werror jit/translate.c jit/run.c -o "$work/jit"
clang utm-main.c "$f/qemu-x86_64-softmmu.framework/qemu-x86_64-softmmu" \
    -Wl,-rpath,"$f" -o "$work/qemu"
cd "$work"
file ./jit ./qemu
./qemu --version
python3 -B "$src/jit/bench.py"
