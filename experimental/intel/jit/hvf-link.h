// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "jit.h"
#include "x86-interp.h"

enum { HVF_REVOKED = 0x51, HVF_REGION_BYTES = 256 };

typedef struct {
    uint64_t cr3, physical[2];
    uint8_t bytes[HVF_REGION_BYTES];
} HVFSource;

// A stopped single vCPU. Each zero-initialized slot owns its output
// region. Keep entry, rip, length, split, code and capacity fixed for
// its lifetime. The two blocks and their exit map are one publication.
typedef struct {
    uint64_t entry, rip;
    unsigned length, split;
    // Optional fixed compiler for a bounded region. NULL selects the pair translator.
    size_t (*compile)(const uint8_t *, size_t, unsigned, uint32_t *, HVFFault *);
    uint32_t *code;
    size_t capacity; // ARM words
    size_t words;
    HVFFault sites[MAX_WORDS];
    HVFSource source;
    uint64_t generation;
} HVFLink;

// The vCPU must be stopped before trapping old entries and return PCs.
void hvf_link_revoke(HVFLink *);

// Check every executable page before dispatch. Reuse identical code
// or replace the whole pair. On failure no executable entry survives.
X86Step hvf_link_prepare(HVFLink *, X86Memory *);

// Return fresh page-table paths even on cache hits with identical backing.
X86Step hvf_link_prepare_traced(HVFLink *, X86Memory *, X86Path paths[2]);

// A saved ARM PC may resume only inside its original publication.
bool hvf_link_current(HVFLink *, X86Memory *, uint64_t generation);
