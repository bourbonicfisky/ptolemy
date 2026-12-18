#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Default to an in-memory kernel check. Optional read-only root comparison.
set -eu
if [ "${1:-}" = --bench ]; then
    src=$(cd "$(dirname "$0")" && pwd)/jit
    bench=$(mktemp "${TMPDIR:-/tmp}/pt-dbt.XXXXXXXX")
    trap 'rm -f "$bench"' EXIT
    clang -arch arm64 -std=c11 -O3 -flto -Wall -Wextra -Werror -I"$src/../../../include" \
        "$src/x86-mmu.c" "$src/x86-system.c" "$src/x86-dbt.c" "$src/bench-x86-dbt.c" -o "$bench"
    shift
    "$bench" "$@"
    exit
fi
# Keep the optional profile on stdout for jit/profile-map.py. Only the
# architectural log participates in the interpreter comparison.
profile=
if [ "${1:-}" = --profile ]; then
    profile=-DPT_XNU_PROFILE
    shift
fi
summary=--summary
if [ "${1:-}" = --require-full ]; then
    profile=-DPT_XNU_PROFILE
    summary=--require-full
    shift
fi
disk=
if [ "${1:-}" = --compare-root ]; then
    disk=${2:?expected a stopped standalone disk}
    shift 2
fi
case $# in
    0) media="$(dirname "$0")/../../../VM-Tests/prior-runs"
       set -- "$media/esp/mach_kernel" "$media/Extensions.mkext" ;;
    2) ;;
    *) echo "Usage: $0 [--bench [--require-full] | [--profile] [--require-full] [--compare-root disk.qcow2]] [mach_kernel Extensions.mkext]" >&2; exit 1 ;;
esac
src=$(cd "$(dirname "$0")" && pwd)/jit
work=$(mktemp -d "${TMPDIR:-/tmp}/pt-xnu.XXXXXXXX")
trap 'rm -f "$work/arm" "$work/ref" "$work/log" "$work/dbt" "$work/storage" "$work/check" "$work/runner"; rmdir "$work"' EXIT
build() {
    clang -arch arm64 -std=c11 -O3 -flto -DPT_COMPARE_ROOT -DPT_X86_HVF $profile -Wall -Wextra -Werror "$src/x86-mmu.c" "$src/x86-system.c" "$src/x86-dbt.c" \
        -I"$src/../../../include" \
        "$src/../../../src/platform.c" "$src/../../../src/hid.c" "$src/../../../src/ohci.c" \
        "$src/x86-ahci.c" -lsqlite3 -framework Hypervisor "$src/xnu-image.c" "$src/$1.c" -o "$work/$2"
    codesign -s - -f --entitlements "$src/../../../epicycle/hv.entitlements" "$work/$2"
}
build test-x86-system check
"$work/check"
build test-x86-ahci storage
(cd "$work"; ./storage)
build test-x86-dbt dbt
"$work/dbt"
(profile="$profile -DPT_DBT_TEST_ROLLOVER"; build test-x86-dbt dbt; "$work/dbt")
build xnu-run runner
if [ -z "$disk" ]; then
    if [ "$summary" = --require-full ]; then
        "$work/runner" --check "$1" "$2" >"$work/log" || { cat "$work/log"; exit 1; }
        cat "$work/log"
        python3 -B "$src/profile-map.py" "$summary" "$work/log"
    else
        "$work/runner" --check "$1" "$2"
    fi
    exit
fi
run_root() {
    PT_XNU_INTERPRET=$1 /usr/bin/time -p "$work/runner" --check-root "$disk" "$2" "$3" >"$work/log" ||
        { tail -15 "$work/log"; return 1; }
    if [ -n "$profile" ] && [ "$1" = 0 ]; then
        python3 -B "$src/profile-map.py" "$summary" "$work/log" >&2
        sed -n '/^PASS XNU root/,$p' "$work/log"
    else
        tail -4 "$work/log"
    fi
    grep -q '^RAM checksum=' "$work/log"
    if [ "$1" = 0 ]; then
        grep -q '^ARM64 translated=[1-9]' "$work/log"
    fi
    grep -Ev '^(CPU |ARM64 |HVF |precise |retry |f7 u32 |fence |0fae memory )' "$work/log" >"$work/$4"
}
run_root 0 "$1" "$2" arm
run_root 1 "$1" "$2" ref
diff -u "$work/ref" "$work/arm"
echo "PASS matching translated and reference root boots, including RAM checksum"
