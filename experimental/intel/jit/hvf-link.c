// SPDX-License-Identifier: GPL-2.0-or-later
#include "hvf-link.h"
#include <string.h>

// A region spans at most two 4 KiB pages. Fetch only the required bytes.
// Walk both pages before copying so all accessed-bit writes are visible.
static X86Step fetch(const HVFLink *link, X86Memory *mem, HVFSource *src, X86Path *paths)
{
    const uint64_t rip = link->rip;
    unsigned limit = link->compile ? HVF_REGION_BYTES : MAX_CODE;
    if (!link->length || link->length > limit || rip > UINT64_MAX - (link->length - 1))
        return (X86Step){ .status = STEP_UNSUPPORTED, .address = rip };
    unsigned left = 4096 - (rip & 4095);
    unsigned first = link->length < left ? link->length : left;
    src->cr3 = mem->cr3;
    for (unsigned i = 0; i < (link->length > first ? 2u : 1u); ++i) {
        uint64_t address = rip + i * first;
        X86Walk walk = x86_walk_traced(mem, address, X86_FETCH, true, paths ? &paths[i] : NULL);
        if (walk.status != X86_MAPPED || walk.writable)
            return (X86Step){ .status = walk.status == X86_PAGE_FAULT ? STEP_PAGE_FAULT :
                                       walk.status == X86_NONCANONICAL ? STEP_NONCANONICAL :
                                       STEP_UNSUPPORTED,
                              .address = address, .error = walk.error };
        src->physical[i] = walk.physical;
    }
    memcpy(src->bytes, mem->ram + src->physical[0], first);
    if (link->length > first)
        memcpy(src->bytes + first, mem->ram + src->physical[1], link->length - first);
    return (X86Step){ .status = STEP_OK };
}

void hvf_link_revoke(HVFLink *link)
{
    if (!link->words)
        return;
    // Trap stale branches and interior returns, including any suffix
    // left behind by a shorter replacement.
    for (size_t i = 0; i < link->words; ++i)
        link->code[i] = 0xd4200000 | (HVF_REVOKED << 5);
    __builtin___clear_cache((char *)link->code, (char *)(link->code + link->words));
    memset(link->sites, 0, link->words * sizeof(*link->sites));
    link->words = 0;
}

static X86Step refresh(HVFLink *link, X86Memory *mem, HVFSource *src, X86Path *paths)
{
    X86Step step = fetch(link, mem, src, paths);
    if (step.status != STEP_OK || link->source.cr3 != src->cr3 ||
        memcmp(link->source.physical, src->physical, sizeof(src->physical)) ||
        memcmp(link->source.bytes, src->bytes, link->length))
        hvf_link_revoke(link);
    return step;
}

X86Step hvf_link_prepare(HVFLink *link, X86Memory *mem)
{
    return hvf_link_prepare_traced(link, mem, NULL);
}

X86Step hvf_link_prepare_traced(HVFLink *link, X86Memory *mem, X86Path paths[2])
{
    if (paths)
        paths[1].count = 0;
    HVFSource src = {0};
    X86Step step = refresh(link, mem, &src, paths);
    if (step.status != STEP_OK || link->words)
        return step;
    uint32_t output[MAX_WORDS];
    HVFFault sites[MAX_WORDS];
    size_t words = (link->compile ? link->compile : translate_hvf_pair)(
        src.bytes, link->length, link->split, output, sites);
    if (!words || words > MAX_WORDS || !link->code || words > link->capacity || link->generation == UINT64_MAX)
        return (X86Step){ .status = STEP_UNSUPPORTED, .address = link->rip };
    memcpy(link->code, output, words * sizeof(*output));
    __builtin___clear_cache((char *)link->code, (char *)(link->code + words));
    memcpy(link->sites, sites, words * sizeof(*sites));
    link->source = src;
    ++link->generation;
    link->words = words;
    return step;
}

bool hvf_link_current(HVFLink *link, X86Memory *mem, uint64_t generation)
{
    if (!link->words || generation != link->generation)
        return false;
    HVFSource src = {0};
    return refresh(link, mem, &src, NULL).status == STEP_OK && link->words;
}
