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
    profile="$profile -DPT_XNU_PRIMARY -DPT_SNOW_BRIDGE -DPT_SNOW_NET -DPT_SNOW_MEDIA -DPT_SNOW_CAMERA -DPT_SNOW_WEB"
    clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
        -O2 -Wall -lSystem -framework Cocoa -framework IOKit -lobjc \
        "$src/../guest-share.m" "$src/../guest-start.s" -o "$out/guest-share"
fi
# The project headers are searched for quoted includes only: on a
# case-insensitive volume -I would let <Block.h> (from dispatch.h) find the
# project's block.h, and that lookup makes later builds see the file under
# the wrong case.
# The web gateway of the PowerPC engine (src/web_macos.m and Antikythera),
# from the same sources as that engine's build (tools/build-optics.sh).
# Antikythera's scripts become bytes in a header; it is generated outside
# the output directory, which may be an application bundle, and rewritten
# by every build.
web=
if [ "${PT_XNU_PRIMARY:-0}" = 1 ]; then
    top="$src/../../.."
    generated=$(mktemp -d "${TMPDIR:-/tmp}/ptolemy-snow-generated.XXXXXX")
    trap 'rm -rf "$generated"' EXIT
    sh "$src/build-snow-efi.sh" "$generated"
    profile="$profile -DPT_SNOW_EFI -DPT_SNOW_VIDEO"
    if [ -n "${PT_SNOW_SDK:-}" ]; then
        sh "$src/../build-snow-video.sh" "$out"
    elif [ -n "${PT_SNOW_VIDEO:-}" ] && [ -f "$PT_SNOW_VIDEO" ]; then
        cp -X "$PT_SNOW_VIDEO" "$out/ptvideo.zip"
    else
        rm -f "$out/ptvideo.zip"
    fi
    clang -O2 -arch arm64 -std=c11 -Wall -Wextra -Werror -iquote "$top/include" \
        "$src/x86-ahci.c" "$src/snow-resize.c" -lsqlite3 -o "$out/ptolemy-resize"
    codesign -f -s - "$out/ptolemy-resize"
    (cd "$top/src/antikythera" && xxd -i mirror.js && xxd -i client.js) |
        sed 's/^unsigned char/static const unsigned char/; s/^unsigned int/static const unsigned int/' > "$generated/antikythera_scripts.inc"
    web="$top/src/web.c $top/src/web_macos.m $top/src/antikythera_macos.m $top/src/antikythera/qt_movie.c"
    web="$web $top/src/antikythera/font.c $top/src/antikythera/font-html.m $top/src/antikythera/egress.m"
    web="$web -framework WebKit -framework CoreText -framework CoreGraphics -framework ImageIO -framework Network -framework AppKit"
fi
build() {
    name=$1
    shift
    if [ "${PT_XNU_PRIMARY:-0}" = 1 ]; then
        set -- "$@" -iquote "$generated" $web "$top/src/video_guest.c" "$top/src/video_macos.c" -framework VideoToolbox
        set -- "$@" "$src/snow-bridge.c" "$src/../../../src/net_user.c" "$src/../../../src/block.c" \
            "$src/../../../src/scsi.c" "$src/../../../src/usb_msc.c" "$src/../../../src/usb_uvc.c" \
            -fobjc-arc "$src/../../../src/camera_macos.m" -framework AVFoundation -framework CoreMedia -framework CoreVideo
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
            -Wall -Werror -O2 -lSystem -framework Cocoa -framework OpenGL -lobjc \
            "$src/../guest-gfx.m" "$src/../guest-start.s" -o "$out/guest-gfx"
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
build "$viewer" -DPT_XNU_WINDOW -fobjc-arc "$src/xnu-window.m" -framework AppKit -framework MetalFX -framework Metal -framework IOSurface -framework QuartzCore
