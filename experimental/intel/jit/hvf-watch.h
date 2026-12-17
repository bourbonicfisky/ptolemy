// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "hvf-link.h"

enum { HVF_WATCH_MAX = 16, HVF_GRANULE = 16384, HVF_WATCH_CODE = 1, HVF_WATCH_TABLE = 2 };

// One stopped vCPU, one zero-initialized watch per VM. Each physical
// granule has a single initially RW stage-2 mapping. Untracked host writes (including
// interpreter and MMU updates), remaps and root switches require end first.
// Apply a contiguous run atomically. A failed call leaves that run unchanged.
typedef bool (*HVFProtect)(void *context, uint64_t offset, size_t bytes, bool writable);
typedef struct {
    HVFLink *link;
    uint64_t generation;
    X86Path paths[2];
} HVFMember;

typedef struct {
    HVFMember members[HVF_WATCH_MAX];
    unsigned members_count;
    X86Memory memory;
    HVFProtect protect;
    void *context;
    struct {
        uint64_t offset;
        unsigned kind;
    } ranges[HVF_WATCH_MAX * 2 * (4 + 1)]; // two fetches, four levels and code per fetch
    unsigned count;
    bool armed;
} HVFWatch;

// A failed begin with nonzero count or a failed end requires another
// end or VM teardown before running. Never use a partial watch.
bool hvf_watch_group(HVFWatch *, HVFLink *const *, unsigned, X86Memory *, HVFProtect, void *context);
bool hvf_watch_begin(HVFWatch *, HVFLink *, X86Memory *, HVFProtect, void *context);
bool hvf_watch_end(HVFWatch *);
bool hvf_watch_current(const HVFWatch *, const HVFLink *, const X86Memory *);
unsigned hvf_watch_kind(const HVFWatch *, uint64_t physical);

// Only for a stopped vCPU at a verified aligned MOV store. Recheck the
// shadow translation before committing. Leave unaffected links protected.
// The caller must discard shadow data mappings after page-table writes.
bool hvf_watch_store(HVFWatch *, X86Memory *, uint64_t linear, uint64_t physical,
                     uint64_t value, unsigned bytes, unsigned *retired);
