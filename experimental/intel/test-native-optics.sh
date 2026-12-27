#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu
tmp=${1:?provide a fresh absolute output directory}
cd "$(dirname "$0")"
mkdir -p "$tmp"
sh optics/build.sh "$tmp/liboptics.a" pci
clang -O2 -Wall -Wextra -Werror jit/test-xnu-optics.c "$tmp/liboptics.a" \
    -framework Foundation -framework Metal -lc++ -o "$tmp/test-device"
clang -O2 -Wall -Wextra -Werror -DPT_XNU_PRIMARY jit/test-xnu-optics.c "$tmp/liboptics.a" \
    -framework Foundation -framework Metal -lc++ -o "$tmp/test-primary"
op=../../src/optics
clang -O2 -Wall -Wextra -Werror -I"$op" -I../../include jit/test-snow-pacing.c "$tmp/liboptics.a" \
    -framework Foundation -framework Metal -lc++ -o "$tmp/test-pacing"
"$tmp/test-pacing"
clang -O2 -Wall -Werror -I"$op" -I../../include optics/test-r500.c "$op/r300_state.c" \
    "$op/foundation/pm4.c" "$op/foundation/shader_decode.c" "$op/foundation/shader_eval.c" \
    "$op/foundation/shader_msl.c" -o "$tmp/test-r500"
mkdir -p "$tmp/fixtures"
"$tmp/test-r500" "$tmp/desktop.fixture" "$tmp/fixtures"
# Depth output, output targets and IF/ELSE/ENDIF: the draw builder's part, the programs in Metal against the
# CPU, and the product's fragment stage at each internal resolution.
clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror -I"$op" -I"$op/foundation" -I../../include \
    optics/test-r500-draw.c "$op/r300_state.c" "$op/pixel.c" "$op/foundation/pm4.c" \
    "$op/foundation/shader_decode.c" "$op/foundation/shader_eval.c" -o "$tmp/test-r500-draw"
"$tmp/test-r500-draw" 2>/dev/null
swiftc -module-cache-path "$tmp/swift-cache" optics/test-msl.swift -o "$tmp/test-msl"
"$tmp/test-msl" "$tmp/fixtures"
clang++ -std=c++17 -fobjc-arc -O2 -Wall -Wextra -Werror -I"$op" -I"$op/foundation" \
    ../../tests/optics-r500-fragment-metal.mm "$tmp/liboptics.a" -framework Metal -framework Foundation \
    -o "$tmp/test-r500-fragment-metal"
for scale in 1 1.5 2; do
    "$tmp/test-r500-fragment-metal" "$scale"
done
sh optics/build.sh "$tmp/test-r500-packets" packets
"$tmp/test-r500-packets"
swiftc -module-cache-path "$tmp/swift-cache" optics/test-desktop.swift -o "$tmp/test-desktop"
nasm -f bin -DX1600 -Dfb=0x8000 optics/packet.inc -o "$tmp/packet"
(unset OPTICS_INTERNAL OPTICS_STRICT OPTICS_2D_CONTRACT; "$tmp/test-device" "$tmp/packet")
nasm -f bin -DX1600 -DFINDER_MAD -Dfb=0x8000 optics/packet.inc -o "$tmp/fade"
(unset OPTICS_INTERNAL OPTICS_STRICT OPTICS_2D_CONTRACT
 PT_TEST_FINDER_MAD=1 "$tmp/test-device" "$tmp/fade")
# Both fixtures reuse a single source five times. A shadowed offset used
# to disable cache insertion for the VRAM surface starting at byte zero.
for mode in PT_TEST_ZERO PT_TEST_GART; do
    hits=0
    if [ "$mode" = PT_TEST_GART ]; then hits=5; fi
    (unset OPTICS_INTERNAL OPTICS_STRICT OPTICS_2D_CONTRACT PT_TEST_ZERO PT_TEST_GART
     env "$mode=1" "$tmp/test-device" "$tmp/packet") >"$tmp/$mode.log" 2>&1 || {
        cat "$tmp/$mode.log"
        exit 1
    }
    grep -F "5 reused ($hits GART by content)" "$tmp/$mode.log"
    if grep -F 'VRAM watch' "$tmp/$mode.log"; then exit 1; fi
done
for panel in 0 1 2 3; do
    "$tmp/test-primary" "$tmp/packet" "$panel"
done
OPTICS_INTERNAL=1 OPTICS_STRICT=1 OPTICS_2D_CONTRACT=1 "$tmp/test-device" "$tmp/packet"
"$tmp/test-desktop" "$tmp/desktop.fixture"
