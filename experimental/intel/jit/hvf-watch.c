// SPDX-License-Identifier: GPL-2.0-or-later
#include "hvf-watch.h"
#include <string.h>

static uint64_t base(uint64_t physical)
{
    return physical & ~(uint64_t)(HVF_GRANULE - 1);
}

static void include_page(HVFWatch *w, uint64_t address, unsigned kind)
{
    uint64_t offset = base(address);
    unsigned i = 0;
    while (i < w->count && w->ranges[i].offset < offset)
        ++i;
    if (i == w->count || w->ranges[i].offset != offset) {
        for (unsigned j = w->count; j > i; --j)
            w->ranges[j] = w->ranges[j-1];
        w->ranges[i].offset = offset;
        w->ranges[i].kind = 0;
        ++w->count;
    }
    w->ranges[i].kind |= kind;
}

bool hvf_watch_end(HVFWatch *w)
{
    w->armed = false;
    while (w->count) {
        unsigned first = w->count - 1;
        while (first && w->ranges[first-1].offset + HVF_GRANULE == w->ranges[first].offset)
            --first;
        if (!w->protect(w->context, w->ranges[first].offset, (w->count - first) * HVF_GRANULE, true))
            return false;
        w->count = first;
    }
    return true;
}

bool hvf_watch_begin(HVFWatch *w, HVFLink *link, X86Memory *mem,
                     HVFProtect protect, void *context)
{
    return hvf_watch_group(w, &link, 1, mem, protect, context);
}

static bool same_memory(const HVFWatch *w, const X86Memory *mem)
{
    return w->memory.ram == mem->ram && w->memory.size == mem->size && w->memory.cr3 == mem->cr3;
}

static unsigned span(const HVFLink *link, unsigned page)
{
    unsigned first = 4096 - (link->rip & 4095);
    if (first > link->length)
        first = link->length;
    return page ? link->length - first : first;
}

static bool unchanged(const HVFLink *link, const X86Memory *mem)
{
    unsigned n = span(link, 0);
    return !memcmp(link->source.bytes, mem->ram + link->source.physical[0], n) &&
           (n == link->length || !memcmp(link->source.bytes + n, mem->ram + link->source.physical[1],
                                        link->length - n));
}

bool hvf_watch_group(HVFWatch *w, HVFLink *const *links, unsigned count, X86Memory *mem,
                     HVFProtect protect, void *context)
{
    if (w->count || !links || !count || count > HVF_WATCH_MAX || !protect ||
        !mem || mem->size % HVF_GRANULE)
        return false;
    for (unsigned k = 0; k < count; ++k) {
        HVFMember *m = &w->members[k];
        for (unsigned j = 0; j < k; ++j)
            if (links[j] == links[k])
                return false;
        if (!links[k] || hvf_link_prepare_traced(links[k], mem, m->paths).status != STEP_OK)
            return false;
        m->link = links[k];
        m->generation = links[k]->generation;
    }
    // A later walk can set accessed bits in an earlier member's code
    // through an alias. Validate the final byte snapshots before arming.
    for (unsigned k = 0; k + 1 < count; ++k) {
        if (!unchanged(links[k], mem)) {
            hvf_link_revoke(links[k]);
            return false;
        }
    }
    w->members_count = count;
    w->memory = *mem;
    w->protect = protect;
    w->context = context;
    for (unsigned k = 0; k < count; ++k) {
        const X86Path *paths = w->members[k].paths;
        for (unsigned i = 0; i < 2 && paths[i].count; ++i) {
            include_page(w, links[k]->source.physical[i], HVF_WATCH_CODE);
            for (unsigned j = 0; j < paths[i].count; ++j)
                include_page(w, paths[i].slots[j], HVF_WATCH_TABLE);
        }
    }
    // Coalesce adjacent granules for HVF, keeping separate fault kinds.
    for (unsigned i = 0; i < w->count;) {
        unsigned first = i++;
        while (i < w->count && w->ranges[i-1].offset + HVF_GRANULE == w->ranges[i].offset)
            ++i;
        if (!protect(context, w->ranges[first].offset, (i - first) * HVF_GRANULE, false)) {
            w->count = first;
            hvf_watch_end(w);
            return false;
        }
    }
    w->armed = true;
    return true;
}

bool hvf_watch_current(const HVFWatch *w, const HVFLink *link, const X86Memory *mem)
{
    if (!w->armed || !link || !link->words || !same_memory(w, mem))
        return false;
    for (unsigned k = 0; k < w->members_count; ++k)
        if (w->members[k].link == link)
            return w->members[k].generation == link->generation;
    return false;
}

unsigned hvf_watch_kind(const HVFWatch *w, uint64_t physical)
{
    if (w->armed)
        for (unsigned i = 0; i < w->count; ++i)
            if (w->ranges[i].offset == base(physical))
                return w->ranges[i].kind;
    return 0;
}

// Check exact table slots and executable byte ranges, never the entire
// host granule. A remap invalidates the captured walk even if the new
// backing currently contains the same instruction bytes.
static bool affected(const HVFMember *m, uint64_t start, uint64_t end)
{
    for (unsigned i = 0; i < 2 && m->paths[i].count; ++i) {
        uint64_t code = m->link->source.physical[i];
        if (code < end && start < code + span(m->link, i))
            return true;
        for (unsigned j = 0; j < m->paths[i].count; ++j) {
            uint64_t slot = m->paths[i].slots[j];
            if (slot < end && start < slot + 8)
                return true;
        }
    }
    return false;
}

bool hvf_watch_store(HVFWatch *w, X86Memory *mem, uint64_t linear, uint64_t physical,
                     uint64_t value, unsigned bytes, unsigned *retired)
{
    if (!w->armed || !same_memory(w, mem) || !hvf_watch_kind(w, physical) ||
        !x86_ready_store(mem, linear, physical, bytes))
        return false;
    *retired = 0;
    uint8_t *dst = mem->ram + physical;
    uint64_t old = 0;
    memcpy(&old, dst, bytes);
    uint64_t changed = old ^ (bytes == 4 ? (uint32_t)value : value);
    if (!changed)
        return true;
    memcpy(dst, &value, bytes);
    for (unsigned k = 0; k < w->members_count; ++k) {
        HVFMember *m = &w->members[k];
        if (!m->link->words)
            continue;
        bool hit = false;
        for (uint64_t bits = changed; bits; ) {
            unsigned shift = __builtin_ctzll(bits) & ~7u;
            uint64_t address = physical + shift / 8;
            if (affected(m, address, address + 1)) {
                hit = true;
                break;
            }
            bits &= ~(UINT64_C(255) << shift);
        }
        if (!hit)
            continue;
        hvf_link_revoke(m->link);
        *retired |= 1u << k;
    }
    return true;
}
