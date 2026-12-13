#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Only run on a private source tree extracted by build-pci.sh.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tree=$1
[ "$(cat "$tree/VERSION")" = 10.0.2 ] || exit 1
dest="$tree/hw/display"
[ ! -e "$dest/pt-optics.c" ] || exit 1
patch -d "$tree" -p1 < "$here/snow-idle.patch"
sh "$here/build.sh" "$dest/libptoptics.a" pci
cp "$here/pt-optics.c" "$here/pci-core.h" "$dest/"
cat >> "$dest/meson.build" <<'MESON'

system_ss.add(files('pt-optics.c'),
              cc.find_library('ptoptics', dirs: meson.current_source_dir(), static: true),
              declare_dependency(link_args: ['-framework', 'Metal', '-framework', 'Foundation', '-lc++']))
MESON
