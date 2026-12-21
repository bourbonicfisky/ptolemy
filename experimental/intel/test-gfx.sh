#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# The Snow Leopard graphics suite (gfx-tests.h, guest-gfx.m): Quartz
# Extreme, OpenGL and Core Image in a guest, each OpenGL scene and Core
# Image filter compared with Apple's software renderer in the same guest.
#
#   sh test-gfx.sh <build directory> <disk.qcow2> <mach_kernel> <Extensions.mkext> [pictures directory]
#
# The build directory is one made by build-native-snow.sh with
# PT_XNU_PRIMARY=1 (ptolemy-xnu139 and guest-gfx). The disk must start to
# a logged-in desktop; with PT_XNU_OVERLAY set its saved changes are used,
# and the suite leaves nothing behind worth keeping, so pass a copy.
# A failed comparison leaves both pictures in the pictures directory, the
# one under test on the left (NN.ppm) and as raw RGBA (NN.rgba).
#
# The comparison is strict, so it runs at the guest's own resolution
# (OPTICS_INTERNAL=1). At the default internal resolution of x1.5 edges,
# lines and mipmap choices differ from the reference by design; set
# PT_GFX_INTERNAL=1.5 or 2 to see by how much.
set -eu
bin=${1:?build directory}; disk=${2:?disk}; kernel=${3:?mach_kernel}; cache=${4:?Extensions.mkext}
log=$(mktemp -t ptolemy-gfx)
trap 'rm -f "$log"' EXIT
export OPTICS_INTERNAL="${PT_GFX_INTERNAL:-1}"
export PT_XNU_PANEL="${PT_XNU_PANEL:-1600x900}"
if [ -n "${5:-}" ]; then mkdir -p "$5"; export PT_XNU_GFX_PICTURES="$5"; fi
status=0
"$bin/ptolemy-xnu139" --check-gfx "$disk" "$kernel" "$cache" "$bin/guest-gfx" >"$log" 2>&1 || status=$?
grep -a -E '^(PASS|FAIL|SKIP) (gfx|Snow Leopard graphics suite)' "$log" || true
grep -a -q '^PASS Snow Leopard graphics suite' "$log" || { echo "FAIL graphics suite did not pass (viewer exit $status)"; tail -5 "$log"; exit 1; }
