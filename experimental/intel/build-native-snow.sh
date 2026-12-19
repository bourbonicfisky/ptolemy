#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the independent diagnostic and its single-window framebuffer viewer.
set -eu
viewer=ptolemy-screen139
if [ "${1:-}" = --product ]; then
    viewer=ptolemy-snow
    shift
fi
if [ "$#" != 1 ]; then
    echo "Usage: sh $0 [--product] output-directory" >&2
    exit 1
fi
src=$(cd "$(dirname "$0")" && pwd)/jit
out=$1
mkdir -p "$out"
profile=
if [ "${PT_XNU_PROFILE:-0}" = 1 ]; then profile=-DPT_XNU_PROFILE; fi
if [ "${PT_XNU_PRIMARY:-0}" = 1 ]; then
    : "${PT_XNU_OPTICS:?primary display requires Optics}"
    profile="$profile -DPT_XNU_PRIMARY -DPT_SNOW_BRIDGE -DPT_SNOW_NET -DPT_SNOW_MEDIA"
    clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
        -O2 -Wall -lSystem -framework Cocoa -framework IOKit -lobjc \
        "$src/../guest-share.m" "$src/../guest-start.s" -o "$out/guest-share"
fi
# The project headers are searched for quoted includes only: on a
# case-insensitive volume -I would let <Block.h> (from dispatch.h) find the
# project's block.h, and that lookup makes later builds see the file under
# the wrong case.
build() {
    name=$1
    shift
    if [ "${PT_XNU_PRIMARY:-0}" = 1 ]; then
        set -- "$@" "$src/snow-bridge.c" "$src/../../../src/net_user.c" "$src/../../../src/block.c" \
            "$src/../../../src/scsi.c" "$src/../../../src/usb_msc.c"
    fi
    if [ -n "${PT_XNU_OPTICS:-}" ]; then
        set -- "$@" -DPT_XNU_OPTICS "$PT_XNU_OPTICS" -framework Foundation -framework Metal -lc++
    fi
    set -- "$@" -DPT_XNU_AUDIO "$src/../../../src/audio.c" "$src/../../../src/audio_macos.c" "$src/../../../src/dma.c" -framework AudioUnit -framework AudioToolbox -DPT_X86_HVF -framework Hypervisor
    clang $profile -arch arm64 -std=c11 -O3 -flto -Wall -Wextra -Werror \
        "$src/x86-mmu.c" "$src/x86-system.c" "$src/x86-dbt.c" -iquote "$src/../../../include" -Wno-nonportable-include-path \
        "$src/../../../src/platform.c" "$src/../../../src/hid.c" "$src/../../../src/ohci.c" \
        "$src/x86-ahci.c" -lsqlite3 \
        "$src/xnu-image.c" "$src/xnu-run.c" "$@" -o "$out/$name"
    codesign -f -s - --entitlements "$src/../../../epicycle/hv.entitlements" "$out/$name"
    codesign --verify --strict "$out/$name"
}
if [ "$viewer" != ptolemy-snow ]; then
    if [ "${PT_XNU_PRIMARY:-0}" = 1 ]; then
        clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
            -Wall -O2 -lSystem -framework Cocoa -framework OpenGL -lobjc -DPT_NATIVE_PROBE \
            "$src/../guest-gpu.m" "$src/../guest-start.s" -o "$out/guest-gpu"
        clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
            -Wall -O2 -lSystem "$src/../guest-audio.c" "$src/../guest-start.s" -o "$out/guest-audio"
        clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
            -Wall -O2 -lSystem "$src/../guest-network.c" "$src/../guest-start.s" -o "$out/guest-network"
        clang -DCHECK_HTTP -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
            -Wall -O2 -lSystem "$src/../guest-network.c" "$src/../guest-start.s" -o "$out/guest-network-http"
        build ptolemy-xnu139 -DPT_NATIVE_PROBE
    else
        build ptolemy-xnu139
    fi
fi
build "$viewer" -DPT_XNU_WINDOW -fobjc-arc "$src/xnu-window.m" -framework AppKit
