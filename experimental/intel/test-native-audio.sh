#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test-audio"; rmdir "$tmp"' EXIT
set --
if [ "${PT_AUDIO_SANITIZE:-0}" = 1 ]; then
    set -- -fsanitize=address,undefined -fno-sanitize-recover=all
fi
clang "$@" -std=c11 -O2 -Wall -Wextra -Werror -DPT_XNU_AUDIO -I../../include \
    jit/test-xnu-audio.c ../../src/platform.c ../../src/audio.c ../../src/dma.c \
    ../../src/ohci.c ../../src/hid.c -o "$tmp/test-audio"
"$tmp/test-audio"
