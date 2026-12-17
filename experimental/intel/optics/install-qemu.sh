#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Only run on a private source tree extracted by build-pci.sh.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tree=$1
[ "$(cat "$tree/VERSION")" = 10.0.2 ] || exit 1
if [ "${PT_SNOW_CORE:-0}" = 1 ] && [ "${PT_SNOW_SHUFFLE:-0}" = 1 ]; then
    echo "Select one Snow CPU experiment per build" >&2
    exit 1
fi
if { [ "${PT_SNOW_NATIVE:-0}" = 1 ] || [ "${PT_GUEST_PROFILE:-0}" = 1 ] || [ "${PT_SNOW_WAYS:-0}" = 1 ] ||
     [ "${PT_SNOW_MEMORY:-0}" = 1 ] || [ "${PT_SNOW_DIV32:-0}" = 1 ] ||
     [ "${PT_SNOW_SCALAR:-0}" = 1 ]; } && [ "${PT_SNOW_CORE:-0}" != 1 ]; then
    echo "Profiling, four-way lookup, REP retry spacing, DIV32, native vector chains and scalar SSE require the Intel-119 core patches" >&2
    exit 1
fi
dest="$tree/hw/display"
[ ! -e "$dest/pt-optics.c" ] || exit 1
patch -d "$tree" -p1 < "$here/snow-idle.patch"
patch -d "$tree" -p1 < "$here/snow-jit.patch"
# Give the guest game, drivers and OS more slots for translated branches.
patch -d "$tree" -p1 < "$here/snow-jump-cache.patch"
patch -d "$tree" -p1 < "$here/snow-lookup.patch"
patch -d "$tree" -p1 < "$here/snow-dispatch.patch"
patch -d "$tree" -p1 < "$here/snow-local-flush.patch"
patch -d "$tree" -p1 < "$here/snow-core.patch"
patch -d "$tree" -p1 < "$here/snow-rep32.patch"
patch -d "$tree" -p1 < "$here/snow-fp.patch"
# Intel-119 experiments use the Intel-117 vector path.
if [ "${PT_SNOW_CORE:-0}" = 1 ]; then
    for feature in registers links flags reuse; do
        patch -d "$tree" -p1 < "$here/snow-$feature.patch"
    done
    if [ "${PT_SNOW_NATIVE:-0}" = 1 ]; then
        patch -d "$tree" -p1 < "$here/snow-chain.patch"
        cp "$here/../jit/pt-chain.h" "$tree/target/i386/tcg/"
    fi
    if [ "${PT_SNOW_WAYS:-0}" = 1 ]; then
        patch -d "$tree" -p1 < "$here/snow-ways.patch"
    fi
    if [ "${PT_SNOW_MEMORY:-0}" = 1 ]; then
        patch -d "$tree" -p1 < "$here/snow-memory.patch"
    fi
    if [ "${PT_SNOW_NATIVE:-0}" = 1 ]; then
        patch -d "$tree" -p1 < "$here/snow-strings.patch"
        cp "$here/../jit/pt-strings.h" "$tree/target/i386/tcg/system/"
    fi
    if [ "${PT_SNOW_DIV32:-0}" = 1 ]; then
        patch -d "$tree" -p1 < "$here/snow-div32.patch"
    fi
    if [ "${PT_GUEST_PROFILE:-0}" = 1 ]; then
        patch -d "$tree" -p1 < "$here/snow-profile.patch"
        cp "$here/pt-guest-profile.h" "$tree/accel/tcg/"
    fi
fi
# Intel-118 improved vector loops but lost the paired Halo run.
if [ "${PT_SNOW_SHUFFLE:-0}" = 1 ]; then
    patch -d "$tree" -p1 < "$here/snow-shuffle.patch"
fi
patch -d "$tree" -p1 < "$here/snow-platform.patch"
patch -d "$tree" -p1 < "$here/snow-tablet.patch"
patch -d "$tree" -p1 < "$here/snow-audio.patch"
patch -d "$tree" -p1 < "$here/snow-iso.patch"
patch -d "$tree" -p1 < "$here/snow-timing.patch"
cp "$here/pt-snow-timing.h" "$tree/include/qemu/"
cp "$here/../jit/pt-sse-fp.h" "$tree/target/i386/tcg/"
if [ "${PT_SNOW_SCALAR:-0}" = 1 ]; then
    patch -d "$tree" -p1 < "$here/snow-scalar.patch"
fi
if [ "${PT_SNOW_NATIVE:-0}" = 1 ]; then
    patch -d "$tree" -p1 < "$here/snow-region.patch"
    cp "$here/../jit/pt-region.h" "$here/../jit/pt-region-audit.h" "$tree/target/i386/tcg/"
fi
cp "$here/../jit/pt-neon.h" "$here/../jit/pt-scalar.h" "$tree/include/tcg/"
sh "$here/build.sh" "$dest/libptoptics.a" pci
cp "$here/pt-optics.c" "$here/rv-modes.h" "$here/pci-core.h" "$dest/"
cat >> "$dest/meson.build" <<'MESON'

system_ss.add(files('pt-optics.c'),
              cc.find_library('ptoptics', dirs: meson.current_source_dir(), static: true),
              declare_dependency(link_args: ['-framework', 'Metal', '-framework', 'Foundation', '-lc++']))
MESON
