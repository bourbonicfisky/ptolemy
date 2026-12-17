#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu
app=${1:-"$PWD/Ptolemy Native.app"}
case "$app" in
    /*.app) ;;
    *.app) app="$PWD/$app" ;;
    *) echo "Supply an output .app path" >&2; exit 2 ;;
esac
if [ -e "$app" ]; then
    echo "Output already exists: $app" >&2; exit 1
fi
cd "$(dirname "$0")"
work=$(mktemp -d "${TMPDIR:-/tmp}/pt-native.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
kernel() {
    name=$1
    shift
    nasm -f bin -DPT_EXPORT "$@" jit/mandelbrot.asm -o "$work/$name.bin"
    xxd -i -n "$name" "$work/$name.bin" >> "$work/kernels.h"
}
kernel ref
kernel small -DPT_RASTER
kernel medium -DPT_RASTER -DPT_WIDTH=1024 -DPT_HEIGHT=640
kernel large -DPT_RASTER -DPT_WIDTH=1920 -DPT_HEIGHT=1080
bundle="$work/Ptolemy Native.app"
mkdir -p "$bundle/Contents/MacOS" "$bundle/Contents/Resources"
cp jit/native-Info.plist "$bundle/Contents/Info.plist"
cp ../../assets/engine.icns "$bundle/Contents/Resources/"
binary="$bundle/Contents/MacOS/PtolemyNative"
clang -I"$work" -Ijit -arch arm64 -mcpu="${PT_JIT_CPU:-native}" -O2 -ffp-contract=off \
    -Wall -Wextra -Werror -DPT_HVF_TEST -framework Hypervisor \
    jit/hvf-link.c jit/hvf-watch.c jit/hvf-sse.c jit/translate.c jit/x86-mmu.c \
    jit/native-frame.c -fobjc-arc -framework Cocoa jit/native-window.m -o "$binary"
codesign -s - -f --entitlements ../../epicycle/hv.entitlements "$bundle"
codesign --verify --strict "$bundle"
mv "$bundle" "$app"
echo "$app"
