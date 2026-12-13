// Single-threaded cache for one code image at guest offset zero. No native
// entry points escape this file. Validate the full path before dispatch.
#include "jit.h"
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef struct {
    uint64_t used;
    unsigned pc;
    Layout layout;
    uint8_t bytes[MAX_CODE];
    int successor;
} Slot;

struct Cache {
    uint32_t *arena;
    Slot slots[CACHE_SLOTS];
    Stats stats;
    uint64_t clock;
};

enum { ARENA_BYTES = CACHE_SLOTS * MAX_WORDS * sizeof(uint32_t) };
// Each prefix consumes at least four bytes, leaving >=8 for the loop.
// LRU therefore cannot evict a slot already selected for this dispatch.
_Static_assert(CACHE_SLOTS >= (MAX_CODE - 8) / 4 + 1, "chain exceeds cache");
_Static_assert(ARENA_BYTES < (1u << 27), "B displacement out of range");

Cache *cache_create(void) {
    Cache *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->arena = mmap(NULL, ARENA_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                    MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
    if (c->arena == MAP_FAILED) {
        free(c);
        return NULL;
    }
    return c;
}

void cache_destroy(Cache *c) {
    munmap(c->arena, ARENA_BYTES);
    free(c);
}

Stats cache_stats(const Cache *c) { return c->stats; }

static uint32_t *entry(Cache *c, int slot) {
    return c->arena + slot * MAX_WORDS;
}

static void publish(uint32_t *dst, const uint32_t *src, size_t words) {
    size_t bytes = words * sizeof *src;
    pthread_jit_write_protect_np(0);
    memcpy(dst, src, bytes);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(dst, bytes);
}

static void discard(Cache *c, int id) {
    c->slots[id].used = 0;
    for (int i = 0; i < CACHE_SLOTS; ++i) {
        Slot *s = &c->slots[i];
        if (s->used && s->successor == id) {
            uint32_t trap = 0xd4200000;
            publish(entry(c, i) + s->layout.words - 1, &trap, 1);
            s->successor = -1;
        }
    }
}

void cache_invalidate(Cache *c, unsigned offset, unsigned length) {
    if (!length || offset >= MAX_CODE)
        return;
    for (int i = 0; i < CACHE_SLOTS; ++i) {
        Slot *s = &c->slots[i];
        if (s->used && offset < s->pc + s->layout.length &&
            (offset >= s->pc || s->pc - offset < length)) {
            discard(c, i);
            c->stats.invalidations++;
        }
    }
}

static int lookup(Cache *c, const uint8_t *code, unsigned len, unsigned pc) {
    int victim = 0;
    for (int i = 0; i < CACHE_SLOTS; ++i) {
        Slot *s = &c->slots[i];
        if (s->used && s->pc == pc) {
            unsigned size = s->layout.length;
            if (size <= len && (s->layout.advance || size == len) &&
                !memcmp(code, s->bytes, size)) {
                s->used = ++c->clock;
                c->stats.hits++;
                return i;
            }
            discard(c, i);
            c->stats.invalidations++;
            victim = i;
            break;
        }
        if (s->used < c->slots[victim].used)
            victim = i;
    }
    uint32_t words[MAX_WORDS];
    Layout layout = translate_block(code, len, pc, words);
    if (!layout.words)
        return -1;
    Slot *s = &c->slots[victim];
    if (s->used) {
        discard(c, victim);
        c->stats.evictions++;
    }
    publish(entry(c, victim), words, layout.words);
    *s = (Slot){.used = ++c->clock, .pc = pc, .layout = layout, .successor = -1};
    memcpy(s->bytes, code, layout.length);
    c->stats.translations++;
    return victim;
}

int cache_run(Cache *c, const uint8_t *code, size_t len, State *state) {
    if (len > MAX_CODE || !state->gpr[1] || state->gpr[1] > 100000000)
        return -1;
    int first = -1, prev = -1;
    unsigned pc = 0;
    for (;;) {
        if (len - pc < 8)
            return -1;
        int id = lookup(c, code + pc, (unsigned)len - pc, pc);
        if (id < 0)
            return -1;
        if (first < 0)
            first = id;
        if (prev >= 0 && c->slots[prev].successor != id) {
            Slot *from = &c->slots[prev];
            uint32_t *branch = entry(c, prev) + from->layout.words - 1;
            // Enter after the three GPR loads. XMM state crosses via State.
            ptrdiff_t delta = entry(c, id) + 3 - branch;
            uint32_t jump = 0x14000000 | ((uint32_t)delta & 0x03ffffff);
            publish(branch, &jump, 1);
            from->successor = id;
            c->stats.links++;
        }
        unsigned advance = c->slots[id].layout.advance;
        if (!advance)
            break;
        if (advance > len - pc)
            return -1;
        pc += advance;
        prev = id;
    }
    unsigned (*run)(State *) = (void *)entry(c, first);
    return (int)run(state);
}
