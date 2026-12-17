// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Linear boot display reserved above the desktop's usable RAM.
enum { X86_VIDEO_BASE = 1 << 30 };
#ifdef PT_XNU_PRIMARY
enum { X86_VIDEO_SIZE = 8 << 20 }; // Covers the 1920 × 1080 host scanout copy.
#else
enum { X86_VIDEO_SIZE = 4 << 20 };
#endif

// One stopped CPU, little-endian physical RAM [0, size). Four-level
// long mode, 36 physical bits, WP and NXE on. No PCID, PKU, SMEP or SMAP.
typedef struct {
    uint8_t *ram;
    size_t size;
    uint64_t cr3;
} X86Memory;

typedef enum { X86_READ, X86_WRITE, X86_FETCH } X86Access;
typedef enum {
    X86_MAPPED, X86_PAGE_FAULT, X86_NONCANONICAL, X86_FALLBACK
} X86WalkStatus;

typedef struct {
    X86WalkStatus status;
    unsigned error;         // #PF error bits only for X86_PAGE_FAULT
    uint64_t physical;      // includes the byte offset
    unsigned page_shift;
    bool writable;          // effective x86 write permission
    bool dirty;             // clean writable pages must trap the first store
} X86Walk;

// Exact physical byte offsets of the table entries used by a successful walk.
typedef struct {
    uint64_t slots[4];
    unsigned count;
} X86Path;

// Check an already dirty shadow write without committing any additional A/D bits.
bool x86_ready_store(X86Memory *, uint64_t linear, uint64_t physical, unsigned bytes);
X86Walk x86_walk_traced(X86Memory *, uint64_t linear, X86Access, bool user, X86Path *);
// Resolve RAM without changing A/D bits. Fall back if a table update is needed.
X86Walk x86_walk_ready(X86Memory *, uint64_t linear, X86Access, bool user, X86Path *);
X86Walk x86_walk(X86Memory *, uint64_t linear, X86Access, bool user);

// Resolve both halves before committing a split data operand (1 to 512 bytes). Caller
// holds the same stopped-CPU guarantee as x86_walk. The second physical
// address is meaningful only when the operand crosses a 4 KiB boundary.
typedef struct {
    X86WalkStatus status;
    unsigned error;
    uint64_t fault_address;
    uint64_t physical[2];
    unsigned first_bytes;
} X86Operand;

X86Operand x86_operand(X86Memory *, uint64_t linear, unsigned bytes, X86Access, bool user);

// A separate supervisor path for aligned, 32-bit device registers. Only
// succeeds outside guest RAM. Never install its result as a host RAM pointer.
X86Walk x86_device_walk(X86Memory *, uint64_t linear, X86Access);

// Allow uncached supervisor reads in the first MiB of guest RAM.
X86Walk x86_firmware_read(X86Memory *, uint64_t linear);

// Observe guest RAM for diagnostics without setting page-table accessed bits.
bool x86_peek(X86Memory *, uint64_t linear, void *out, unsigned bytes, bool user);

#ifdef PT_XNU_PRIMARY
X86Walk x86_video_walk(X86Memory *,uint64_t,X86Access,bool);
#endif
