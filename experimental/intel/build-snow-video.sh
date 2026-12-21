#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Use the optional 10.6 SDK from the Mac OS X DVD. No system-wide install.
set -eu
sdk=${PT_SNOW_SDK:?Set PT_SNOW_SDK to MacOSX10.6.sdk}
src=$(cd "$(dirname "$0")" && pwd)
top="$src/../.."
mkdir -p "$1"
out=$(cd "$1" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/snow-video.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
c="Ptolemy Video.component/Contents"
mkdir -p "$c/MacOS" "$c/Resources"
for f in "$top/guest/video/component.c" "$src/guest-video.c"; do
    clang -target i386-apple-macos10.6 -O2 -isysroot "$sdk" -iquote "$top/include" -iquote "$src/jit" \
        -Wno-deprecated-declarations -c "$f"
done
xcrun ld-classic -arch i386 -platform_version macos 10.6 10.6 -syslibroot "$sdk" \
    -bundle -o "$c/MacOS/Ptolemy Video" component.o guest-video.o -framework QuickTime -framework Carbon -lSystem
python3 "$top/guest/video/make-rsrc.py" "$c/Resources/Ptolemy Video.rsrc" --i386 --check
cp -X "$top/guest/video/Info.plist" "$c/"
ditto -c -k --norsrc --keepParent "Ptolemy Video.component" "$out/ptvideo.zip"
