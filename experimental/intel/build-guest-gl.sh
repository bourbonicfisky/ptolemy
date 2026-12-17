#!/bin/sh
# Build x86-64 diagnostics using the current Mac SDK, entirely on the VM volume.
set -eu
cd "$(dirname "$0")"
work=$(python3 -B vm_storage.py)
export TMPDIR="$work/"
# Snow Leopard needs LC_UNIXTHREAD. Current SDKs omit crt1.10.6.o.
build_guest() {
    name=$1
    shift
    clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
        -Wall -O2 -lSystem "$@" guest-start.s -o "$work/$name"
    otool -l "$work/$name" | grep -q LC_UNIXTHREAD
}
build_guest guest-fullscreen -Wno-deprecated-declarations -framework ApplicationServices -framework OpenGL guest-fullscreen.c
build_guest guest-gl -framework OpenGL guest-gl.c
build_guest guest-blend -msse2 guest-blend.c
build_guest guest-lines -msse2 guest-lines.c
build_guest guest-core guest-core.c
build_guest guest-fp -msse2 -ffp-contract=off guest-fp.c
build_guest guest-launch guest-launch.c
build_guest guest-desktop -framework Cocoa -lobjc guest-desktop.m
build_guest guest-apps -framework Cocoa -lobjc guest-apps.m
build_guest guest-gpu -framework Cocoa -framework OpenGL -lobjc guest-gpu.m
build_guest guest-window -framework Cocoa -framework OpenGL -lobjc guest-window.m
echo "$work"
