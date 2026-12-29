#!/bin/sh
set -eu
cd "$(dirname "$0")"
if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ "$1" != --native ]; }; then
    echo "Usage: sh test-jit.sh [--native]" >&2
    exit 2
fi
case "$(uname -s):$(uname -m)" in
    Darwin:arm64) ;;
    *) echo "Run in a native Apple silicon macOS shell" >&2; exit 1 ;;
esac
# Apple Clang selects the local CPU. Use apple-m1 for a baseline build.
cpu=${PT_JIT_CPU:-native}
case "$cpu" in
    native|apple-m1) ;;
    *) echo "PT_JIT_CPU must be native or apple-m1" >&2; exit 1 ;;
esac
clang -arch arm64 -mcpu="$cpu" -### -x c -c /dev/null 2>&1 |
    sed -n 's/.*"-target-cpu" "\([^"]*\)".*/JIT host CPU target = \1/p'

work=$(python3 -B vm_storage.py)
trap 'rm -rf "$work"' EXIT
export TMPDIR="$work/" TMP="$work" TEMP="$work"
# No external emulator, firmware, guest media or assembler.
clang -arch arm64 -O2 -Wall -Wextra -Werror jit/snow-bridge.c jit/test-snow-bridge.c -o "$work/test-sharing"
"$work/test-sharing"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror jit/test-snow-pause.c -o "$work/test-pause"
"$work/test-pause"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror jit/test-snow-type.c -o "$work/test-type"
"$work/test-type"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror jit/test-snow-frame-pace.c -o "$work/test-frame-pace"
"$work/test-frame-pace"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror jit/test-snow-pointer-lead.c -o "$work/test-pointer-lead"
"$work/test-pointer-lead"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror jit/test-snow-beam.c -o "$work/test-beam"
"$work/test-beam"
# The host's reader for boot files, against volumes made by this Mac: a
# GUID table and an Apple partition map, a directory large enough for index
# nodes, and a file in more than eight pieces.
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror jit/test-snow-hfs.c -o "$work/test-hfs"
clang -arch arm64 -std=c11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror jit/test-snow-ddc.c -o "$work/test-ddc"
"$work/test-ddc"
clang -arch arm64 -std=c11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror jit/test-snow-kernelcache.c -o "$work/test-kernelcache"
"$work/test-kernelcache"
if [ -n "${PT_TEST_DESKTOP:-}" ]; then
    # The diagnostic runner enables profiling. Also check the actual
    # viewer without it, with and without the native graphics backend.
    for mode in "" "-DPT_XNU_OPTICS -DPT_XNU_PRIMARY -DPT_SNOW_BRIDGE -DPT_SNOW_NET -DPT_SNOW_MEDIA -DPT_SNOW_CAMERA -DPT_SNOW_WEB"; do
        clang -arch arm64 -std=c11 -fsyntax-only -Wall -Wextra -Werror \
            -DPT_XNU_WINDOW -DPT_XNU_AUDIO -DPT_X86_HVF $mode \
            -iquote ../../include -Wno-nonportable-include-path jit/xnu-run.c
    done
    echo "PASS non-profiling Snow Leopard viewer compilation with and without Optics"
    for layout in GPTSPUD SPUD; do
        hdiutil create -quiet -size 48m -fs HFS+ -layout "$layout" -volname "PtolemyTest$$" "$work/hfs-$layout.dmg"
        mounted=$(hdiutil attach -nobrowse -noautoopen "$work/hfs-$layout.dmg" 2>/dev/null)
        device=$(printf '%s\n' "$mounted" | awk 'NR==1 {print $1}')
        volume=$(printf '%s\n' "$mounted" | sed -n 's|.*\(/Volumes/PtolemyTest.*\)$|\1|p' | head -1)
        test -d "$volume"
        mkdir -p "$volume/System/Library/Many"
        i=0
        while [ $i -lt 1500 ]; do printf '%s\n' "$i" > "$volume/System/Library/Many/File Number $i.txt"; i=$((i+1)); done
        # Two files grown in turns end up interleaved on the volume.
        i=0
        while [ $i -lt 24 ]; do
            dd if=/dev/urandom bs=65536 count=1 2>/dev/null >> "$volume/mach_kernel"
            dd if=/dev/urandom bs=65536 count=1 2>/dev/null >> "$volume/System/Library/Other"
            sync
            i=$((i+1))
        done
        cp "$volume/mach_kernel" "$volume/System/Library/Other" "$volume/System/Library/Many/File Number 777.txt" "$work/"
        hdiutil detach -quiet "$device"
        hdiutil convert -quiet -format UDTO -o "$work/hfs-$layout.raw" "$work/hfs-$layout.dmg"
        "$work/test-hfs" "$work/hfs-$layout.raw.cdr" /mach_kernel "$work/mach_kernel" /MACH_KERNEL "$work/mach_kernel" \
            /System/Library/Other "$work/Other" "/system/library/many/file number 777.txt" "$work/File Number 777.txt" \
            /mach_kernel -fragmented /System/Library/Missing -missing /System/Library/Many/Nothing -missing | sed "s/^PASS/PASS $layout/"
        rm -f "$work/mach_kernel" "$work/Other" "$work/File Number 777.txt" "$work/hfs-$layout.dmg" "$work/hfs-$layout.raw.cdr"
    done
    # The prelinked kernel, on volumes: found beside other names, refused
    # when older than the Extensions folder or made for another kernel, and
    # never taken from an interrupted kextcache's leftover.
    mkdir -p "$work/kc"
    "$work/test-kernelcache" make "$work/kc"
    for case in good stale other leftover none; do
        hdiutil create -quiet -size 24m -fs HFS+ -layout GPTSPUD -volname "PtolemyCache$$" "$work/kc-$case.dmg"
        mounted=$(hdiutil attach -nobrowse -noautoopen "$work/kc-$case.dmg" 2>/dev/null)
        device=$(printf '%s\n' "$mounted" | awk 'NR==1 {print $1}')
        volume=$(printf '%s\n' "$mounted" | sed -n 's|.*\(/Volumes/PtolemyCache.*\)$|\1|p' | head -1)
        test -d "$volume"
        startup="$volume/System/Library/Caches/com.apple.kext.caches/Startup"
        mkdir -p "$startup" "$volume/System/Library/Extensions"
        i=0
        while [ $i -lt 300 ]; do : > "$startup/aaa cache $i"; : > "$startup/zzz cache $i"; i=$((i+1)); done
        cp "$work/kc/kernel" "$volume/mach_kernel"
        name=kernelcache_x86_64.0A1B2C3D; from=good; stamp=202601020304.06; want=-
        case $case in
            good) want="$work/kc/plain"; cp "$work/kc/other" "$startup/kernelcache_x86_64.00000001"
                  touch -t $stamp "$startup/kernelcache_x86_64.00000001" ;;
            stale) stamp=202601020304.05 ;;
            other) from=other ;;
            leftover) name=kernelcache_x86_64.0A1B2C3D.v0tj ;;
            none) name=Extensions.mkext ;;
        esac
        cp "$work/kc/$from" "$startup/$name"
        touch -t $stamp "$startup/$name"
        touch -t 202601020304.05 "$volume/System/Library/Extensions"
        hdiutil detach -quiet "$device"
        hdiutil convert -quiet -format UDTO -o "$work/kc-$case.raw" "$work/kc-$case.dmg"
        "$work/test-kernelcache" volume "$work/kc-$case.raw.cdr" "$work/kc/kernel" "$want"
        rm -f "$work/kc-$case.dmg" "$work/kc-$case.raw.cdr"
    done
    echo "PASS kernel cache on a volume: current one found, stale, foreign and leftover ones refused"
    # The host's writer for the sharing helper, on journaled volumes made by
    # this Mac: checked by fsck_hfs after every round, then mounted and read.
    clang -arch arm64 -std=c11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror jit/test-snow-hfs-write.c -o "$work/test-hfs-write"
    hfs_make() { # name size, then a command run with the volume mounted
        hdiutil create -quiet -size "$2" -fs HFS+J -layout GPTSPUD -volname "PtolemyWrite$$" "$work/$1.dmg"
        mounted=$(hdiutil attach -nobrowse -noautoopen "$work/$1.dmg" 2>/dev/null)
        device=$(printf '%s\n' "$mounted" | awk 'NR==1 {print $1}')
        volume=$(printf '%s\n' "$mounted" | sed -n 's|.*\(/Volumes/PtolemyWrite.*\)$|\1|p' | head -1)
        test -d "$volume"
        mkdir -p "$volume/Library/Application Support" "$volume/Library/LaunchAgents" "$volume/Users/someone/Library/LaunchAgents"
        if [ -n "${3:-}" ]; then eval "$3"; fi
        hdiutil detach -quiet "$device"
        hdiutil convert -quiet -format UDTO -o "$work/$1.raw" "$work/$1.dmg"
        rm -f "$work/$1.dmg"
    }
    hfs_check() {
        mounted=$(hdiutil attach -nomount -nobrowse -imagekey diskimage-class=CRawDiskImage "$work/$1.raw.cdr" 2>/dev/null)
        device=$(printf '%s\n' "$mounted" | awk 'NR==1 {print $1}')
        part=$(printf '%s\n' "$mounted" | awk '/Apple_HFS/ {print $1}')
        if ! fsck_hfs -fn "$part" > "$work/fsck.log" 2>&1; then cat "$work/fsck.log"; hdiutil detach -quiet "$device"; exit 1; fi
        hdiutil detach -quiet "$device"
    }
    hfs_mount() {
        mounted=$(hdiutil attach -nobrowse -noautoopen -imagekey diskimage-class=CRawDiskImage "$work/$1.raw.cdr" 2>/dev/null)
        device=$(printf '%s\n' "$mounted" | awk 'NR==1 {print $1}')
        volume=$(printf '%s\n' "$mounted" | sed -n 's|.*\(/Volumes/PtolemyWrite.*\)$|\1|p' | head -1)
        test -d "$volume"
    }
    # Enough names in one folder for leaf and index nodes to split.
    hfs_make stress 400m 'i=0; while [ $i -lt 300 ]; do echo $i > "$volume/Library/LaunchAgents/com.example.agent-$i.plist"; i=$((i+1)); done'
    round=1
    while [ $round -le 24 ]; do
        "$work/test-hfs-write" "$work/stress.raw.cdr" write $round 64
        hfs_check stress
        round=$((round+1))
    done
    hfs_mount stress
    "$work/test-hfs-write" "$volume" verify 24 64
    hdiutil detach -quiet "$device"
    hfs_make tools 64m
    "$work/test-hfs-write" "$work/tools.raw.cdr" tools 3 1   # placed
    hfs_check tools
    "$work/test-hfs-write" "$work/tools.raw.cdr" tools 2 1   # the bundled one is there
    "$work/test-hfs-write" "$work/tools.raw.cdr" tools 3 2   # another replaces it
    hfs_check tools
    hfs_mount tools
    "$work/test-hfs-write" "$volume" verify 2 0
    plutil -lint "$volume/Library/LaunchAgents/org.ptolemy.SnowSharing.plist" >/dev/null
    hdiutil detach -quiet "$device"
    "$work/test-hfs-write" "$work/tools.raw.cdr" unclean 0 0
    "$work/test-hfs-write" "$work/tools.raw.cdr" tools 2 2   # seen on a volume that will not be written
    "$work/test-hfs-write" "$work/tools.raw.cdr" tools 0 3
    hfs_make user 64m 'touch "$volume/Users/someone/Library/LaunchAgents/org.ptolemy.SnowSharing.plist"'
    "$work/test-hfs-write" "$work/user.raw.cdr" tools 1 1    # a user's own
    hfs_make bare 64m 'rmdir "$volume/Library/LaunchAgents"'
    "$work/test-hfs-write" "$work/bare.raw.cdr" tools 0 1
    rm -f "$work/stress.raw.cdr" "$work/tools.raw.cdr" "$work/user.raw.cdr" "$work/bare.raw.cdr"
    echo "PASS sharing helper placement: placed, kept, replaced, a user's own left alone"
fi
if [ -n "${PT_TEST_DESKTOP:-}" ]; then
    clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror -fobjc-arc -I../../include \
        jit/test-snow-window.m jit/snow-bridge.c ../../src/hid.c ../../src/platform.c \
        -framework AppKit -framework MetalFX -framework Metal -framework IOSurface -framework QuartzCore -o "$work/test-window"
    "$work/test-window"
fi
clang -arch arm64 -O2 -Wall -Wextra -Werror -fobjc-arc jit/test-snow-drop.m jit/snow-bridge.c -framework Foundation -o "$work/test-drop"
"$work/test-drop"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror -Wno-nonportable-include-path -iquote ../../include \
    jit/test-snow-media.c ../../src/ohci.c ../../src/hid.c ../../src/usb_msc.c ../../src/scsi.c ../../src/block.c \
    ../../src/platform.c -o "$work/test-snow-media"
"$work/test-snow-media"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror -I../../include jit/test-snow-net.c \
    ../../src/net_user.c ../../src/ohci.c ../../src/hid.c ../../src/platform.c -o "$work/test-net"
"$work/test-net"
clang -arch arm64 -std=c11 -O2 -Wall -Wextra -Werror -I../../include ../../tests/ohci-quiet.c \
    ../../src/ohci.c ../../src/hid.c ../../src/platform.c -o "$work/test-ohci"
"$work/test-ohci"
clang -arch arm64 -O2 -Wall -Wextra -Werror jit/test-snow-efi.c -o "$work/test-efi"
"$work/test-efi"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_SNOW_EFI \
    jit/x86-mmu.c jit/test-x86-mmu.c -o "$work/test-mmu"
"$work/test-mmu"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
    jit/x86-mmu.c jit/x86-interp.c jit/test-x86-interp.c -o "$work/test-interp"
"$work/test-interp"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
    jit/x86-mmu.c jit/x86-system.c jit/xnu-image.c jit/test-x86-system.c -o "$work/test-system"
"$work/test-system"
if [ -n "${PT_TEST_DESKTOP:-}" ]; then
    sh jit/build-snow-efi.sh "$work"
    clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_SNOW_BRIDGE -DPT_SNOW_EFI -iquote "$work" \
        jit/snow-bridge.c jit/x86-mmu.c jit/x86-system.c jit/xnu-image.c jit/test-x86-system.c \
        -o "$work/test-system-sharing"
    "$work/test-system-sharing"
fi
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_X86_HVF -framework Hypervisor \
    jit/x86-mmu.c jit/x86-system.c jit/x86-dbt.c jit/test-x86-dbt.c -o "$work/test-dbt"
codesign -s - -f --entitlements ../../epicycle/hv.entitlements "$work/test-dbt"
"$work/test-dbt"
PT_XNU_HVF_CACHE=1 "$work/test-dbt"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_X86_HVF -framework Hypervisor \
    jit/x86-mmu.c jit/x86-system.c jit/test-hvf-cache.c -o "$work/test-hvf-cache"
"$work/test-hvf-cache"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror \
    -I../../include ../../src/platform.c ../../src/hid.c ../../src/ohci.c \
    -DPT_AHCI_TEST jit/x86-ahci.c -lsqlite3 jit/test-x86-ahci.c -o "$work/test-ahci"
(cd "$work"; ./test-ahci)
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_HVF_TEST \
    jit/test-hvf-link.c jit/hvf-link.c jit/hvf-watch.c jit/translate.c jit/x86-mmu.c -o "$work/test-link"
"$work/test-link"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_HVF_TEST \
    jit/hvf-sse.c jit/test-hvf-sse.c -o "$work/test-sse"
"$work/test-sse"
clang -arch arm64 -mcpu="$cpu" -O2 -Wall -Wextra -Werror -DPT_HVF_TEST \
    -framework Hypervisor jit/hvf-pages.c jit/hvf-link.c jit/hvf-watch.c jit/translate.c jit/x86-mmu.c jit/x86-interp.c -o "$work/hvf-pages"
codesign -s - -f --entitlements ../../epicycle/hv.entitlements "$work/hvf-pages"
"$work/hvf-pages"
