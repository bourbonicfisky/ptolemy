#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build an isolated QEMU. The compiler needs a symlink-capable filesystem.
# The archive, resulting binary and all guest storage stay on the VM volume.
set -eu
cd "$(dirname "$0")/.."
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
export PYTHONDONTWRITEBYTECODE=1
out=$(python3 -B vm_storage.py)
echo "Optics PCI workspace $out"
tmp=$(mktemp -d /tmp/pt-optics-build.XXXXXXXX)
trap 'rm -rf "$tmp"' EXIT
export TMPDIR="$tmp"
archive=${1:-"$out/qemu-10.0.2.tar.xz"}
if [ "$#" = 0 ]; then
    curl --fail --show-error --location --proto '=https' --max-time 300 \
        https://download.qemu.org/qemu-10.0.2.tar.xz -o "$archive"
fi
expected=ef786f2398cb5184600f69aef4d5d691efd44576a3cff4126d38d4c6fec87759
if [ "$(shasum -a 256 "$archive" | cut -d' ' -f1)" != "$expected" ]; then
    echo "Unexpected QEMU 10.0.2 archive digest" >&2
    exit 1
fi
tar -xJf "$archive" -C "$tmp"
src="$tmp/qemu-10.0.2"
sh optics/install-qemu.sh "$src"
python3 -B optics/test-snow-audio.py "$src"
python3.12 -m venv "$tmp/venv"
"$tmp/venv/bin/python" -m pip install --disable-pip-version-check --no-cache-dir distlib==0.4.5
mkdir "$tmp/build"
(
    cd "$tmp/build"
    "$src/configure" --target-list=x86_64-softmmu --without-default-features \
        --enable-coreaudio --enable-slirp --enable-vvfat --enable-dmg --enable-bzip2 --enable-tcg --enable-pixman --disable-debug-info --disable-werror --disable-docs \
        --python="$tmp/venv/bin/python" || exit 1
    ninja -j8 qemu-system-x86_64
) > "$out/build.log" 2>&1 || { tail -30 "$out/build.log" >&2; exit 1; }
cp "$tmp/build/qemu-system-x86_64" "$out/qemu-system-x86_64"
python3 -B test-snow-jit.py "$out/qemu-system-x86_64"
if [ "${PT_SNOW_CORE:-0}" = 1 ]; then
    python3 -B test-snow-core.py "$out/qemu-system-x86_64"
fi
python3 -B test-snow-idle.py "$out/qemu-system-x86_64"
python3 -B test-optics-pci.py "$out/qemu-system-x86_64"
python3 -B test-optics-pci.py "$out/qemu-system-x86_64" --x1600
python3 -B test-optics-pci.py "$out/qemu-system-x86_64" --primary
