#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Link the same device and executor units as tools/build-optics.sh.
set -eu
cd "$(dirname "$0")/../../.."
p=src/optics
out=$1
mode=$2
obj="$out.objects"
mkdir "$obj"
flags="-O2 -Wall -Wextra -Werror -Iinclude -I$p -I$p/foundation"
frontend="$p/frontend.c"
state="$p/r300_state.c"
main=experimental/intel/optics/host.c
if [ "$mode" = packets ]; then
    # This white-box test includes the frontend and shader state directly.
    frontend=
    state=
    main=experimental/intel/optics/test-r500-packets.c
fi
set -- src/platform.c \
    $frontend "$p"/io.c "$p"/guard.c "$p"/address.c "$p"/timeline.c "$p"/diagnostics.c \
    "$p"/draw.c "$p"/r200.c "$p"/r100.c "$p"/ring.c "$p"/command_stream.c $state \
    "$p"/pixel.c "$p"/foundation/pm4.c "$p"/foundation/shader_decode.c "$p"/foundation/shader_eval.c \
    "$p"/gui2d.c
if [ "$mode" = metal ] || [ "$mode" = pci ]; then
    for f in renderer frontend_metal diagnostics_metal; do
        clang++ -std=c++23 -fobjc-arc -O2 -Wall -Wextra -Werror -I"$p" -I"$p/foundation" -c "$p/$f.mm" -o "$obj/$f.o"
    done
    for f in frontend_host_macos foundation/surface_metal; do
        clang -fobjc-arc $flags -c "$p/$f.m" -o "$obj/${f##*/}.o"
    done
    set -- "$@" "$p"/foundation/msaa.c "$p"/foundation/resolve.c \
        "$p"/foundation/shader_msl.c
    if [ "$mode" = pci ]; then
        clang -fobjc-arc $flags -c experimental/intel/optics/scan-metal.m -o "$obj/scan-metal.o"
        for unit in "$@" experimental/intel/optics/pci-core.c tests/optics-draw-reference.c; do
            clang -std=c11 -D_DARWIN_C_SOURCE $flags -c "$unit" -o "$obj/$(basename "$unit").o"
        done
        ar rcs "$out" "$obj"/*.o
        exit 0
    fi
    set -- "$@" -DPT_OPTICS_METAL "$obj"/*.o -framework Foundation -framework Metal -lc++
else
    set -- "$@" tests/optics-draw-reference.c
fi
clang -std=c11 -D_DARWIN_C_SOURCE $flags "$main" "$@" -o "$out"
