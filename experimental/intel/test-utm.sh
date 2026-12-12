#!/bin/sh
# Local test adapter for UTM's QEMU 10.0.2 framework. Its C ABI is version dependent.
set -eu
cd "$(dirname "$0")"
contents="${UTM_APP:-/Applications/UTM.app}/Contents"
frameworks="$contents/Frameworks"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export QEMU="$tmp/qemu-system-x86_64"
export QEMU_DATA="$contents/Resources/qemu"
clang utm-main.c "$frameworks/qemu-x86_64-softmmu.framework/qemu-x86_64-softmmu" \
    -Wl,-rpath,"$frameworks" -o "$QEMU"
"$QEMU" --version
python3 probe.py
