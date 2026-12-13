#pragma once
#include <stddef.h>
#include <stdint.h>

enum { MAX_CODE = 128, RAM_SIZE = 256, MAX_WORDS = 7 * MAX_CODE + 24 };

typedef struct {
    uint64_t gpr[16];
    uint8_t xmm[3][16];
    uint8_t ram[RAM_SIZE];
} State;

size_t translate(const uint8_t *, size_t, uint32_t *, size_t);

// advance is the taken edge. Conditional blocks also exit at length.
// A zero advance identifies the terminal counted loop.
typedef struct {
    unsigned length, advance, words;
    unsigned conditional, needs_flags, defines_flags;
} Layout;

Layout translate_block(const uint8_t *, unsigned, unsigned, unsigned, uint32_t *);

enum { CACHE_SLOTS = 64 };
typedef struct Cache Cache;
typedef struct {
    uint64_t hits, translations, invalidations, evictions, links;
} Stats;

Cache *cache_create(void);
void cache_destroy(Cache *);
Stats cache_stats(const Cache *);
void cache_invalidate(Cache *, unsigned offset, unsigned length);
// -1 on invalid input, 0 on success, positive faulting byte offset + 1.
int cache_run(Cache *, const uint8_t *, size_t, State *);
