// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
// The first three pages at 0x80000 hold boot_args, memory map and device tree.
#define X86_EFI_BASE UINT64_C(0xffffff8000000000)
enum { X86_EFI_DATA=0x83000, X86_EFI_VARS=0x84000, X86_EFI_CODE=0x8e000,
       X86_EFI_END=X86_EFI_CODE+4096 };
typedef struct { uint64_t lo,hi; } SnowEFIGuid;
typedef struct {
    SnowEFIGuid guid;
    uint32_t attr,size;
    uint16_t name[256];
    uint8_t data[4096];
} SnowEFIVariable;
enum { SNOW_EFI_SLOTS=8 };
typedef struct { SnowEFIVariable slots[SNOW_EFI_SLOTS]; } SnowEFIVars;
_Static_assert(sizeof(SnowEFIVariable)==4632,"EFI variable v1 layout");
