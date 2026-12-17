#!/bin/sh
# Boot a trusted Snow Leopard installer or a previously installed guest.
set -eu
usage() {
    echo "Usage: sh boot-snow.sh [/path/to/installer.dmg] or PT_TARGET=/path/to/disk.qcow2 sh boot-snow.sh --installed" >&2
    exit 2
}
src=$(dirname "$0")
chooser=
if [ "${PT_INTERACTION_TEST:-0}" = 1 ]; then
    [ "$#" -eq 1 ] && [ "$1" = --installed ] && [ "${PT_SNAPSHOT:-0}" = 1 ] &&
        [ "${PT_NETWORK:-}" = none ] && [ -n "${PT_OBSERVE_SECONDS:-}" ] &&
        [ "${PT_WINDOW:-0}" = 1 ] && [ "${PT_DIRECT_POINTER:-0}" = 1 ] &&
        [ "${PT_SHARED_SCANOUT:-0}" = 1 ] && [ "${PT_RV_BOOT:-0}" = 1 ] || usage
fi
if [ "$#" -eq 0 ]; then
    export PT_WINDOW=1
    chooser=$(python3 -B "$src/vm_storage.py")
    trap 'rm -rf "$chooser"' EXIT
    swiftc -O -module-cache-path "$chooser/cache" "$src/GuestDisplay.swift" -o "$chooser/display"
    installer=$("$chooser/display" --choose) || exit 0
    set -- "$installer"
fi
[ "$#" -eq 1 ] || usage
mode=
extra=
iolog=0x4
bootfs=fs0
case "$1" in
    --installed)
        [ -n "${PT_TARGET:-}" ] && [ -z "${PT_NEW_DISK_GIB:-}" ] || usage
        mode=-DPT_INSTALLED
        bootfs=fs1
        set --
        ;;
    *)
        [ -f "$1" ] || usage
        case "$1" in
            *.[dD][mM][gG]) fmt=dmg ;;
            *.[iI][sS][oO]|*.[cC][dD][rR]|*.[tT][oO][aA][sS][tT]) fmt=raw ;;
            *) usage ;;
        esac
        disc=$(printf '%s' "$1" | sed 's/,/,,/g')
        set -- -drive "if=ide,media=cdrom,format=$fmt,readonly=on,file=$disc"
        ;;
esac
case "${PT_SNAPSHOT:-0}" in
    0) ;;
    1) [ -n "$mode" ] || usage ;;
    *) usage ;;
esac
xmode=
private=${PT_TRACE_X1600:-0}
case "${PT_CPU_ONLY:-0}" in
    0) ;;
    1)
        if [ "$private" != 0 ] || [ "${PT_SNAPSHOT:-0}" != 1 ] ||
           [ ! -x "${PT_OPTICS_QEMU:-}" ] || [ "${PT_VIDEO:-std}" != std ]; then
            echo "PT_CPU_ONLY requires an installed snapshot, standard video and private emulator without X1600" >&2
            exit 2
        fi
        private=1
        ;;
    *) usage ;;
esac
cpu=core2duo
idle=idlehalt=0
case "${PT_SNOW_IDLE:-0}" in
    0) ;;
    1)
        if [ "$private" != 1 ]; then
            echo "PT_SNOW_IDLE requires the private emulator" >&2
            exit 2
        fi
        cpu=core2duo,pt-snow-idle=on
        idle=
        ;;
    *) echo "PT_SNOW_IDLE must be 0 or 1" >&2; exit 2 ;;
esac
case "${PT_SNOW_JIT:-0}" in
    0) ;;
    1)
        if [ "$private" != 1 ]; then
            echo "PT_SNOW_JIT requires the private emulator" >&2
            exit 2
        fi
        cpu="$cpu,pt-snow-jit=on"
        ;;
    *) echo "PT_SNOW_JIT must be 0 or 1" >&2; exit 2 ;;
esac
case "${PT_SNOW_DIV:-0}" in
    0) ;;
    1)
        [ "$private" = 1 ] || usage
        cpu="$cpu,pt-snow-div=on"
        ;;
    *) usage ;;
esac
. "$src/display-mode.sh"
echo "Requested GOP mode $resolution" >&2
contents="${UTM_APP:-/Applications/UTM.app}/Contents"
f="$contents/Frameworks"
data="$contents/Resources/qemu"
tmp=$(python3 -B "$src/vm_storage.py")
trap 'rm -rf "$tmp"; if [ -n "${chooser:-}" ]; then rm -rf "$chooser"; fi' EXIT
export TMPDIR="$tmp/" TMP="$tmp" TEMP="$tmp" PT_VM_ROOT="$tmp"
echo "VM workspace $tmp" >&2
mkdir "$tmp/esp"
if [ -n "${PT_NEW_DISK_GIB:-}" ] || [ "${PT_SAVE_CHANGES:-0}" = 1 ]; then
    clang "$src/utm-img.c" -Wl,-rpath,"$f" -o "$tmp/qemu-img"
fi
usb=pci-ohci,id=usb
ports=8
case "${PT_AUDIO:-0}" in
    0) ;;
    1)
        ports=9
        # The private engine presents 44.1 kHz stereo to Snow Leopard.
        # Mix separately for host playback every 2.5 ms.
        set -- "$@" -audiodev coreaudio,id=snow-output,out.frequency=48000,timer-period=2500 \
            -device usb-audio,bus=usb.0,audiodev=snow-output
        ;;
    *) echo "PT_AUDIO must be 0 or 1" >&2; exit 2 ;;
esac
if [ "${PT_WINDOW:-0}" = 1 ]; then
    # Relative input for captured games. Keep all six removable disk ports.
    if [ "${PT_DIRECT_POINTER:-0}" = 1 ] && [ "${PT_RV_BOOT:-0}" = 1 ]; then
        ports=$((ports + 1))
        set -- "$@" -device usb-mouse,bus=usb.0
    fi
    usb="$usb,num-ports=$ports"
    # Keep the installer, guest tools and hard disk on their existing ports.
    # A real optical tray also avoids sharing full-speed USB with audio.
    if [ "${PT_SNAPSHOT:-0}" = 1 ] && [ -n "${PT_TARGET:-}" ]; then
        set -- "$@" -device ide-cd,id=pt-disc,bus=ide.4
        export PT_DISC_TRAY=1
    fi
    if [ -n "${PT_GAME_MODE:-}" ]; then
        # Developer-only validation. One full-screen run per isolated boot.
        [ "${PT_LAUNCHER:-0}" = 0 ] && [ "${PT_INTERACTION_TEST:-0}" = 0 ] &&
            [ "${PT_SHARED_SCANOUT:-0}" = 1 ] && [ "${PT_RV_BOOT:-0}" = 1 ] &&
            [ "${PT_SNAPSHOT:-0}" = 1 ] && [ "${PT_NETWORK:-none}" = none ] &&
            [ "$resolution" != "$PT_GAME_MODE" ] || usage
        case "$PT_GAME_MODE" in 800x600|1024x768|1280x720|1280x800|1600x900|1920x1080) ;; *) usage ;; esac
        PT_GAME_OUTPUT=$(mktemp -d "$(dirname "$tmp")/game.XXXXXXXX")
        export PT_GAME_OUTPUT OPTICS_DRAW_LOG="$PT_GAME_OUTPUT/draws.log"
        echo "Game capture $PT_GAME_OUTPUT" >&2
        cp "$src/GuestDisplay.swift" "$tmp/main.swift"
        swiftc -O -DPT_GAME_TEST -module-cache-path "$tmp/swift-cache" \
            "$tmp/main.swift" "$src/optics/GameProbe.swift" -o "$tmp/display"
    elif [ "${PT_INTERACTION_TEST:-0}" = 1 ]; then
        cp "$src/GuestDisplay.swift" "$tmp/main.swift"
        swiftc -O -DPT_INTERACTION_TEST -module-cache-path "$tmp/swift-cache" \
            "$tmp/main.swift" "$src/optics/InteractionProbe.swift" -o "$tmp/display"
    elif [ "${PT_LAUNCHER:-0}" = 1 ] && [ -x "$src/../../MacOS/snow-display" ]; then
        cp -X "$src/../../MacOS/snow-display" "$tmp/display"
    elif [ -n "${chooser:-}" ]; then
        mv "$chooser/display" "$tmp/display"
    else
        swiftc -O -module-cache-path "$tmp/swift-cache" "$src/GuestDisplay.swift" -o "$tmp/display"
    fi
fi
if [ "${PT_CLIPBOARD:-0}" = 1 ]; then
    if [ "${PT_WINDOW:-0}" != 1 ]; then
        echo "PT_CLIPBOARD requires PT_WINDOW=1" >&2
        exit 2
    fi
    clip_image="$src/clip.iso"
    if [ ! -f "$clip_image" ]; then
        sh "$src/build-clip.sh" "$tmp"
        clip_image="$tmp/clip.iso"
    fi
    set -- "$@" -drive "if=ide,index=3,media=cdrom,readonly=on,format=raw,file=$clip_image"
fi
if [ "${PT_GPU_DISC:-0}" = 1 ]; then
    if [ -n "$mode${PT_NEW_DISK_GIB:-}${PT_TARGET:-}${PT_INSTALLED_EFI:-}" ] && [ "${PT_SNAPSHOT:-0}" != 1 ]; then
        echo "PT_GPU_DISC requires a disposable installer or installed snapshot" >&2
        exit 2
    fi
    built=$(sh "$src/build-guest-gl.sh")
    mkdir "$tmp/diagnostics"
    cp "$built/guest-fullscreen" "$built/guest-gpu" "$built/guest-gl" "$built/guest-blend" "$built/guest-lines" "$built/guest-core" "$built/guest-fp" "$built/guest-launch" "$built/guest-desktop" "$built/guest-apps" "$tmp/diagnostics/"
    if [ -n "${PT_GEEKBENCH_ZIP:-}" ]; then
        cp "$PT_GEEKBENCH_ZIP" "$tmp/diagnostics/gb.zip"
    fi
    hdiutil makehybrid -o "$tmp/gpu.iso" "$tmp/diagnostics" -iso -joliet -default-volume-name PTGPU
    set -- "$@" -drive "if=ide,index=2,media=cdrom,readonly=on,format=raw,file=$tmp/gpu.iso"
fi
if [ "${PT_RV_BOOT:-0}" = 1 ] && [ "${PT_TRACE_X1600:-0}" != 1 ]; then
    echo "PT_RV_BOOT requires PT_TRACE_X1600=1" >&2
    exit 2
fi
if [ "${PT_TRACE_X1600:-0}" = 1 ]; then
    if [ -n "${PT_NEW_DISK_GIB:-}${PT_INSTALLED_EFI:-}" ] ||
       { [ -n "${PT_TARGET:-}" ] && [ "${PT_SNAPSHOT:-0}" != 1 ]; } ||
       [ ! -x "${PT_OPTICS_QEMU:-}" ]; then
        echo "X1600 tracing requires a private PT_OPTICS_QEMU and an installer or installed snapshot" >&2
        exit 2
    fi
    export OPTICS_INTERNAL=1 OPTICS_STRICT=1 OPTICS_2D_CONTRACT=1
    if [ "${PT_RV_DEGRADED:-0}" = 1 ]; then
        [ "${PT_SNAPSHOT:-0}" = 1 ] || usage
        echo "Experimental graphics: unsupported draws may be missing" >&2
        export OPTICS_STRICT=0
    fi
    unset PT_RADEON_ID
    iolog=0xe
    xmode=-DPT_X1600
    if [ "${PT_VIDEO:-std}" != std ]; then
        echo "The diagnostic RV530 aperture requires standard GOP" >&2
        exit 2
    fi
    export PT_RAM_MB=${PT_RAM_MB:-4096}
    if [ "${PT_RV_BOOT:-0}" = 1 ]; then
        case "$resolution" in
            1024x768|1280x800|1600x900|1920x1080) ;;
            *) echo "Unsupported Optics panel size" >&2; exit 2 ;;
        esac
        extra=-DPT_RV_BOOT
    fi
    case "${PT_RV_METAL:-0}" in
        1) renderer=on ;;
        0) renderer=off ;;
        *) echo "PT_RV_METAL must be 0 or 1" >&2; exit 2 ;;
    esac
    qemu="$tmp/qemu"
    cp "$PT_OPTICS_QEMU" "$qemu"
    set -- -vga std -device "pt-optics-x1600-trace,addr=03.0,id=rv530,metal=$renderer" "$@"
elif [ "${PT_CPU_ONLY:-0}" = 1 ]; then
    qemu="$tmp/qemu"
    cp "$PT_OPTICS_QEMU" "$qemu"
    set -- -vga std "$@"
else
    qemu="$tmp/qemu"
    clang "$src/utm-main.c" "$f/qemu-x86_64-softmmu.framework/qemu-x86_64-softmmu" \
        -Wl,-rpath,"$f" -o "$qemu"
fi
case "${PT_CPUS:-4}" in
    1|2|4) ;;
    *) echo "PT_CPUS must be 1, 2 or 4" >&2; exit 2 ;;
esac
machine=q35,accel=tcg
if [ "${PT_TRACE_X1600:-0}" = 1 ]; then
    # Preserve the tested PCI aperture. Q35 remaps additional RAM above 4 GiB.
    machine="$machine,max-ram-below-4g=2G"
fi
platform=
serial=
if [ -n "$mode" ] && [ "$private" = 1 ] && [ -z "${PT_INSTALLED_EFI:-}" ]; then
    # Publish a stable guest ID without exposing the host hardware UUID.
    identity=$(python3 -B "$src/vm_storage.py" --platform-id)
    platform="-DPT_SYSTEM_ID={${identity% *}}"
    serial=",serial=${identity##* }"
    machine="$machine,x-oem-id=PTLMY,x-oem-table-id=MacPro"
fi
if [ -n "${PT_INSTALLED_EFI:-}" ]; then
    # A previously built PT_INSTALLED driver can be reused without a host linker.
    [ -n "$mode" ] || usage
    if [ -n "${PT_RESOLUTION:-}" ]; then
        echo "Unset PT_INSTALLED_EFI to rebuild the driver for PT_RESOLUTION" >&2
        exit 2
    fi
    cp "$PT_INSTALLED_EFI" "$tmp/esp/pt.efi"
else
    for unit in console hfs; do
        clang --target=x86_64-pc-windows-msvc -ffreestanding -mno-red-zone -O2 -Wall "-DPT_WIDTH=$width" "-DPT_HEIGHT=$height" \
            ${platform:+"$platform"} ${mode:+"$mode"} ${xmode:+"$xmode"} ${extra:+"$extra"} -c "$src/$unit.c" -o "$tmp/$unit.obj"
    done
    lld-link /subsystem:efi_boot_service_driver /entry:entry /nodefaultlib \
        "/out:$tmp/esp/pt.efi" "$tmp/console.obj" "$tmp/hfs.obj"
fi
cp "$data/edk2-i386-vars.fd" "$tmp/vars.fd"
code="$data/edk2-x86_64-code.fd"
if [ "${PT_STOCK_OVMF:-0}" != 1 ]; then
    python3 "$src/relocate.py" "$code" "$tmp/relocated.fd"
    code="$tmp/relocated.fd"
fi
# Keep the verbose boot and EFI memory map for diagnostics. The bundled
# desktop still records serial output for startup and panic detection.
verbose='-v '
after_map=memmap
if [ "${PT_SNOW_QUIET:-0}" = 1 ]; then
    verbose=
    # With the 82545EM present, replacing memmap with cls can fault
    # inside OVMF DiskIoDxe before XNU loads. Keep the diagnostic EFI
    # sequence for Ethernet while leaving Darwin verbose output off.
    case "${PT_NETWORK:-none}" in
        none) if [ "${PT_CLIPBOARD:-0}" != 1 ]; then after_map=cls; fi ;;
    esac
fi
{
    if [ -z "$verbose" ]; then printf '%s\r\n' '@echo -off'; fi
    printf '%s\r\n' 'if exist fs0:\pt.efi then' 'load -nc fs0:\pt.efi' \
        'else' 'load -nc fs1:\pt.efi' 'endif' 'map -r' "$after_map" \
        "$bootfs"':\System\Library\CoreServices\boot.efi '"$verbose"'arch=x86_64 serial=3 debug=0x108 keepsyms=1 '"$idle"' io='"$iolog" \
        'echo %lasterror%' 'reset -s'
} > "$tmp/esp/startup.nsh"
python3 "$src/kernel-probe.py" "$qemu" -L "$data" -machine "$machine" -cpu "$cpu" \
    -global ICH9-LPC.disable_s3=1 -smbios 'type=1,manufacturer=Apple,product=MacPro3,,1'"$serial" \
    -m "${PT_RAM_MB:-4096}" -smp "sockets=1,cores=${PT_CPUS:-4},threads=1" -display none -nic none -no-reboot \
    -device "$usb" -device usb-kbd,bus=usb.0 -device usb-tablet,bus=usb.0 \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=qcow2,file=$tmp/vars.fd" \
    -drive "if=virtio,format=raw,readonly=on,file=fat:$tmp/esp" \
    "$@" \
    -qmp stdio -debugcon "file:$tmp/trace" -serial "file:$tmp/serial"
