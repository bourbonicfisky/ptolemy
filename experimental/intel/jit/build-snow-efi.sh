#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build position-independent EFI entry points for the guest, never linked
# into the host executable. The x86-64 Mach-O text must be self-contained.
set -eu
src=$(dirname "$0")
obj="$1/snow-efi.o"
clang -arch x86_64 -ffreestanding -fno-stack-protector -mno-red-zone -mgeneral-regs-only \
    -fno-asynchronous-unwind-tables -Oz -Wall -Wextra -Werror -c "$src/snow-efi.c" -o "$obj"
if otool -r "$obj" | grep -q 'Relocation information'; then
    echo "Snow Leopard EFI code has unresolved relocations" >&2
    exit 1
fi
{
    nm -g "$obj" | awk '$2=="T" && $3~/^_efi_/ { print "#define offset" $3 " 0x" $1 }'
    echo 'static const uint8_t efi_code[] = {'
    otool -X -t "$obj" | awk '{ for(i=2;i<=NF;i++) printf "0x%s,", $i; print "" }'
    echo '};'
} > "$1/snow-efi.inc"
