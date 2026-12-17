// SPDX-License-Identifier: GPL-2.0-or-later
#include "hvf-watch.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { PAGE = 4096 };
static uint64_t ram[16][512];
static X86Memory mem = { (uint8_t *)ram, sizeof(ram), 0 };
static const uint8_t pair[] = {
    0x48,0x01,0xd3, 0x4d,0x01,0xc8, 0x48,0x83,0xe9,1, 0x75,0xf7
};

static void bounds(void)
{
    // Noncontiguous backing in reverse order. Try every page split,
    // including an instruction spanning the boundary and no split.
    uint8_t *lo = (uint8_t *)ram[7], *hi = (uint8_t *)ram[4];
    for (unsigned first = 1; first <= sizeof(pair); ++first) {
        ram[3][6] = PAGE * 7 | 5;
        ram[3][7] = first == sizeof(pair) ? 0 : PAGE * 4 | 5;
        memcpy(lo + PAGE - first, pair, first);
        memcpy(hi, pair + first, sizeof(pair) - first);
        uint32_t code[MAX_WORDS] = {0};
        HVFLink slot = { .rip = 0x7000 - first, .length = sizeof(pair),
                         .split = 3, .code = code, .capacity = MAX_WORDS };
        assert(hvf_link_prepare(&slot, &mem).status == STEP_OK);
        assert(slot.generation == 1 && slot.words && !memcmp(slot.source.bytes, pair, sizeof(pair)));
        assert(hvf_link_current(&slot, &mem, 1));
        // Invalid first-page permission also retires the entire old image.
        size_t words = slot.words;
        ram[3][6] &= ~UINT64_C(4);
        X86Step fault = hvf_link_prepare(&slot, &mem);
        assert(fault.status == STEP_PAGE_FAULT && fault.address == slot.rip && fault.error == 21);
        assert(!slot.words && !hvf_link_current(&slot, &mem, 1));
        for (size_t i = 0; i < words; ++i)
            assert(code[i] == (0xd4200000 | (HVF_REVOKED << 5)));
        ram[3][6] |= 4;
        assert(hvf_link_prepare(&slot, &mem).status == STEP_OK);
        assert(slot.generation == 2 && !hvf_link_current(&slot, &mem, 1));
        assert(hvf_link_current(&slot, &mem, 2));
        uint32_t small = 0x55aa;
        HVFLink short_slot = { .rip = slot.rip, .length = sizeof(pair),
                               .split = 3, .code = &small, .capacity = 1 };
        assert(hvf_link_prepare(&short_slot, &mem).status == STEP_UNSUPPORTED);
        assert(small == 0x55aa && !short_slot.generation && !short_slot.words);
    }
    puts("PASS link cache: all 11 splits, exact page end, permission loss, obsolete generations and short arena");
}

typedef struct {
    unsigned mask, fail_set, fail_clear, calls;
} Protections;

static bool toggle(void *opaque, uint64_t offset, size_t bytes, bool writable)
{
    Protections *p = opaque;
    assert(offset < sizeof(ram) && !(offset % HVF_GRANULE));
    assert(bytes && bytes <= sizeof(ram) - offset && !(bytes % HVF_GRANULE));
    unsigned bits = ((1u << (bytes / HVF_GRANULE)) - 1) << (offset / HVF_GRANULE);
    assert((p->mask & bits) == (writable ? bits : 0));
    ++p->calls;
    if ((writable ? p->fail_clear : p->fail_set) & bits)
        return false;
    p->mask ^= bits;
    return true;
}

static void watches(void)
{
    uint32_t code[MAX_WORDS];
    HVFLink link = { .rip = 0x6ffd, .length = sizeof(pair), .split = 3,
                     .code = code, .capacity = MAX_WORDS };
    HVFWatch watch = {0};
    ram[3][6] = 7 * PAGE | 5;
    ram[3][7] = 12 * PAGE | 5;
    memcpy((uint8_t *)ram[7] + PAGE - 3, pair, 3);
    memcpy(ram[12], pair + 3, sizeof(pair) - 3);
    // The second code page fails after the first and all tables are covered.
    Protections p = { .fail_set = 8 };
    assert(!hvf_watch_begin(&watch, &link, &mem, toggle, &p));
    assert(p.calls == 3); // one combined run, one failed run, one rollback
    assert(!watch.count && !p.mask && !hvf_watch_current(&watch, &link, &mem));
    p.fail_clear = 1;
    assert(!hvf_watch_begin(&watch, &link, &mem, toggle, &p));
    assert(watch.count && !hvf_watch_current(&watch, &link, &mem));
    assert(!hvf_watch_begin(&watch, &link, &mem, toggle, &p));
    p.fail_set = p.fail_clear = 0;
    assert(hvf_watch_end(&watch) && !p.mask);

    assert(hvf_watch_begin(&watch, &link, &mem, toggle, &p));
    assert(watch.count == 3 && p.mask == 11 && hvf_watch_current(&watch, &link, &mem));
    assert(hvf_watch_kind(&watch, 7 * PAGE + 4095) == HVF_WATCH_CODE);
    assert(hvf_watch_kind(&watch, 12 * PAGE) == HVF_WATCH_CODE);
    assert(hvf_watch_kind(&watch, 3 * PAGE) == HVF_WATCH_TABLE);
    X86Memory other = mem;
    other.cr3 = PAGE;
    assert(!hvf_watch_current(&watch, &link, &other));
    ++link.generation;
    assert(!hvf_watch_current(&watch, &link, &mem));
    assert(hvf_watch_end(&watch) && !p.mask && !hvf_watch_kind(&watch, 0));

    // Point the directory at a copy of the same leaf table on the
    // granule containing the second code page. Code identity stays hot.
    memcpy(ram[13], ram[3], PAGE);
    ram[2][0] = 13 * PAGE | 7;
    assert(hvf_watch_begin(&watch, &link, &mem, toggle, &p));
    assert(link.generation == 2 && watch.count == 3 && p.mask == 11);
    assert(hvf_watch_kind(&watch, 12 * PAGE) == (HVF_WATCH_TABLE | HVF_WATCH_CODE));
    assert(hvf_watch_end(&watch) && !p.mask);
    ram[2][0] = 3 * PAGE | 7;
    puts("PASS write watch: split code, shared granules, moved leaf table, stale token and protection rollback");
}

// Compare retained translations against independent slots that rewalk all
// mappings and refetch every byte after each store.
static void differential(void)
{
    enum { N = 3 };
    HVFLink links[2][N] = {0}, *group[N];
    uint32_t output[2][N][MAX_WORDS];
    uint64_t rip[N] = {0x6ffd, 0x8ffd, 0x8080};
    ram[3][6] = ram[3][8] = 7 * PAGE | 5;
    ram[3][7] = ram[3][9] = 12 * PAGE | 5;
    ram[3][10] = 7 * PAGE | 7;
    ram[3][11] = 3 * PAGE | 7;
    ram[3][12] = 12 * PAGE | 7;
    memcpy((uint8_t *)ram[7] + 128, pair, sizeof(pair));
    memcpy(ram[14], ram[12], PAGE);
    for (unsigned i = 0; i < N; ++i) {
        for (unsigned j = 0; j < 2; ++j)
            links[j][i] = (HVFLink){ .rip = rip[i], .length = sizeof(pair), .split = 3,
                                     .code = output[j][i], .capacity = MAX_WORDS };
        group[i] = &links[0][i];
    }
    HVFWatch w = {0};
    Protections p = {0};
    HVFLink *duplicates[] = {group[0], group[0]};
    assert(!hvf_watch_group(&w, duplicates, 2, &mem, toggle, &p));
    assert(!hvf_watch_group(&w, group, HVF_WATCH_MAX+1, &mem, toggle, &p));
    assert(!hvf_watch_group(&w, group, 0, &mem, toggle, &p));
    assert(hvf_watch_group(&w, group, N, &mem, toggle, &p));
    unsigned retired;
    assert(!hvf_watch_store(&w, &mem, 0xa080, 7 * PAGE + 128, 0, 4, &retired)); // D clear
    assert(hvf_watch_end(&w));
    for (unsigned i = 10; i <= 12; ++i)
        assert(x86_walk(&mem, i * PAGE, X86_WRITE, true).status == X86_MAPPED);
    unsigned total = 0;
    for (unsigned test = 0; test < 2048; ++test) {
        for (unsigned i = 0; i < N; ++i)
            assert(hvf_link_prepare(&links[1][i], &mem).status == STEP_OK);
        assert(hvf_watch_group(&w, group, N, &mem, toggle, &p));
        assert(!hvf_watch_store(&w, &mem, 0xa081, 7 * PAGE + 129, 0, 4, &retired));
        assert(!hvf_watch_store(&w, &mem, 0xa080, 7 * PAGE + 132, 0, 4, &retired));
        unsigned va = 0xa000 + ((test * 37) % 1024) * 4;
        switch (test % 8) {
        case 0: va = 0xaffc; break; // two aliases of the head
        case 1: va = 0xc000; break; // two aliases of the tail
        case 2: va = 0xa080; break; // sibling on same page
        case 3: va = 0xb038; break; // only the first tail is remapped
        case 4: va = 0xb070; break; // unused table slot
        }
        unsigned pa = ((va >> 12) == 10 ? 7 : (va >> 12) == 11 ? 3 : 12) * PAGE + (va & 4095);
        uint32_t old, value;
        memcpy(&old, mem.ram + pa, 4);
        if (va == 0xb038)
            value = 14 * PAGE | 5;
        else if (test % 8 == 5)
            value = old;
        else
            value = old ^ (1u << ((test / 8) % 32));
        assert(hvf_watch_store(&w, &mem, va, pa, value, 4, &retired));
        assert(!memcmp(mem.ram + pa, &value, 4));
        bool kept[N];
        for (unsigned i = 0; i < N; ++i)
            kept[i] = hvf_watch_current(&w, group[i], &mem);
        assert(hvf_watch_end(&w) && !p.mask);
        for (unsigned i = 0; i < N; ++i) {
            HVFLink *ref = &links[1][i];
            assert(kept[i] == hvf_link_current(ref, &mem, ref->generation));
            assert(kept[i] == !(retired & (1u << i)));
            total += !kept[i];
        }
        memcpy(mem.ram + pa, &old, 4);
    }
    assert(total);
    printf("PASS 6144 selective comparisons vs full validation, %u retirements\n", total);
}

static double measure(bool change)
{
    enum { RUNS = 11, COUNT = 20000 };
    uint32_t code[MAX_WORDS];
    HVFLink link = { .rip = 0x6000, .length = sizeof(pair), .split = 3,
                     .code = code, .capacity = MAX_WORDS };
    uint8_t *src = (uint8_t *)ram[7];
    memcpy(src, pair, sizeof(pair));
    assert(hvf_link_prepare(&link, &mem).status == STEP_OK);
    uint64_t samples[RUNS];
    for (unsigned i = 0; i < RUNS; ++i) {
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        for (unsigned j = 0; j < COUNT; ++j) {
            if (change)
                src[1] ^= 0x28; // switch ADD and SUB
            assert(hvf_link_prepare(&link, &mem).status == STEP_OK);
        }
        uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
        unsigned pos = i;
        while (pos && samples[pos-1] > elapsed) {
            samples[pos] = samples[pos-1];
            --pos;
        }
        samples[pos] = elapsed;
    }
    assert(link.generation == 1 + (change ? RUNS * COUNT : 0));
    return (double)samples[RUNS/2] / COUNT;
}

int main(void)
{
    for (unsigned i = 0; i < 3; ++i)
        ram[i][0] = (i + 1) * PAGE | 7;
    bounds();
    watches();
    differential();
    double hit = measure(false);
    double replace = measure(true);
    printf("Host link lookup median ns: unchanged %.2f, edit and retranslate %.2f\n", hit, replace);
}
