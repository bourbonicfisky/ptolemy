// Single-threaded cache for a loop graph and independent guest leaves. No native
// entry points escape this file. Validate the reachable graph before dispatch.
#include "jit.h"
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef struct {
    uint64_t used;
    unsigned pc, prefix, counter;
    Layout layout;
    uint8_t bytes[MAX_CODE];
    int successor[2];
} Slot;

typedef struct {
    uint64_t pc, used;
    unsigned length;
    int stack;
    uint8_t bytes[MAX_FUNCTION];
} FunctionSlot;

struct Cache {
    uint32_t *arena;
    Slot slots[CACHE_SLOTS];
    Stats stats;
    uint64_t clock;
    // Last fully validated graph. Never rely on the caller's pointer identity.
    uint8_t image[MAX_CODE];
    unsigned length, blocks;
    int first;
    FunctionSlot functions[FUNCTION_SLOTS];
};

enum { ARENA_BYTES = (CACHE_SLOTS * MAX_WORDS + FUNCTION_SLOTS * FUNCTION_WORDS) * sizeof(uint32_t) };
// Each prefix consumes at least two bytes, leaving >=8 for the loop.
// LRU therefore cannot evict a slot already selected for this dispatch.
_Static_assert(CACHE_SLOTS >= (MAX_CODE - 8) / 2 + 1, "chain exceeds cache");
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
    c->length = 0;
    c->slots[id].used = 0;
    for (int i = 0; i < CACHE_SLOTS; ++i) {
        Slot *s = &c->slots[i];
        if (!s->used)
            continue;
        for (unsigned edge = 0; edge < 2; edge++) {
            if (s->successor[edge] == id) {
                uint32_t trap = 0xd4200000;
                publish(entry(c, i) + s->layout.words - 1 - edge, &trap, 1);
                s->successor[edge] = -1;
            }
        }
    }
}

void function_invalidate(Cache *c, uint64_t pc, uint64_t length) {
    if (!length)
        return;
    for (unsigned i = 0; i < FUNCTION_SLOTS; i++) {
        FunctionSlot *s = &c->functions[i];
        // Difference comparisons also handle a range ending at UINT64_MAX.
        if (s->length && (pc >= s->pc ? pc - s->pc < s->length : s->pc - pc < length)) {
            *s = (FunctionSlot){0};
            c->stats.invalidations++;
        }
    }
}

void cache_invalidate(Cache *c, unsigned offset, unsigned length) {
    function_invalidate(c, offset, length);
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

static int lookup(Cache *c, const uint8_t *code, unsigned len, unsigned pc, unsigned prefix) {
    // A changed loop footer may make a previously writable register
    // the counter, even if all prefix bytes still match.
    unsigned counter = counter_reg(code, len);
    int victim = 0;
    for (int i = 0; i < CACHE_SLOTS; ++i) {
        Slot *s = &c->slots[i];
        if (s->used && s->pc == pc) {
            unsigned size = s->layout.length;
            if (s->counter == counter && s->prefix == prefix && size <= len && (s->layout.advance || size == len) &&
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
    Layout layout = translate_block(code, len, pc, prefix, words);
    if (!layout.words)
        return -1;
    Slot *s = &c->slots[victim];
    if (s->used) {
        discard(c, victim);
        c->stats.evictions++;
    }
    publish(entry(c, victim), words, layout.words);
    *s = (Slot){.used = ++c->clock, .pc = pc, .counter = counter, .layout = layout, .prefix = prefix, .successor = {-1, -1}};
    memcpy(s->bytes, code, layout.length);
    c->stats.translations++;
    return victim;
}

static void link_edge(Cache *c, int from, unsigned edge, int to) {
    Slot *s = &c->slots[from];
    if (s->successor[edge] == to)
        return;
    uint32_t *branch = entry(c, from) + s->layout.words - 1 - edge;
    // Skip the four GPR loads. XMM state crosses via State.
    ptrdiff_t delta = entry(c, to) + ENTRY_LOADS - branch;
    uint32_t jump = 0x14000000 | ((uint32_t)delta & 0x03ffffff);
    publish(branch, &jump, 1);
    s->successor[edge] = to;
    c->stats.links++;
}

int cache_run(Cache *c, const uint8_t *code, size_t len, State *state) {
    if (len < 8 || len > MAX_CODE)
        return -1;
    uint64_t count_reg = state->gpr[counter_reg(code, len)];
    if (!count_reg || count_reg > 100000000)
        return -1;
    if (c->length == len && !memcmp(code, c->image, len)) {
        c->stats.hits += c->blocks;
        unsigned (*run)(State *) = (void *)entry(c, c->first);
        return (int)run(state);
    }
    // A different dispatch can replace or relink any part of the graph.
    c->length = 0;
    // The final JNZ encodes the sole backward edge. Its destination is
    // the loop header and an upper bound on every prefix branch.
    unsigned distance = leaf_exit(code, len) ? 257 - code[len - 2] : 256 - code[len - 1];
    if (distance < 8 || distance > len)
        return -1;
    unsigned loop = (unsigned)len - distance;
    enum { UNSEEN, VALID_FLAGS, MISSING_FLAGS };
    uint8_t incoming[MAX_CODE] = {MISSING_FLAGS};
    int slots[MAX_CODE];
    unsigned order[CACHE_SLOTS], count = 0;
    unsigned pc = 0;
    for (;;) {
        // Visit pending starts in address order. A previously discovered
        // target splits the fallthrough path even without an explicit JMP.
        unsigned limit = pc + 1;
        while (limit < loop && incoming[limit] == UNSEEN)
            limit++;
        unsigned prefix = pc == loop ? 0 : limit - pc;
        int id = lookup(c, code + pc, (unsigned)len - pc, pc, prefix);
        if (id < 0)
            return -1;
        Layout l = c->slots[id].layout;
        if (l.needs_flags && incoming[pc] != VALID_FLAGS)
            return -1;
        slots[pc] = id;
        order[count++] = pc;
        if (pc == loop)
            break;
        if (!l.advance || l.advance > loop - pc)
            return -1;
        unsigned flags = l.defines_flags ? VALID_FLAGS : incoming[pc];
        // A join may consume incoming flags only if every path defines them.
        for (unsigned edge = 0; edge <= l.conditional; edge++) {
            unsigned dest = pc + (edge ? l.length : l.advance);
            if (incoming[dest] < flags)
                incoming[dest] = flags;
        }
        pc += l.length;
        while (pc < loop && incoming[pc] == UNSEEN)
            pc++;
    }
    // Nothing executes until both arms have valid code and resolved exits.
    for (unsigned i = 0; i + 1 < count; i++) {
        pc = order[i];
        int id = slots[pc];
        Layout l = c->slots[id].layout;
        link_edge(c, id, 0, slots[pc + l.advance]);
        if (l.conditional)
            link_edge(c, id, 1, slots[pc + l.length]);
    }
    memcpy(c->image, code, len);
    c->length = (unsigned)len;
    c->blocks = count;
    c->first = slots[0];
    unsigned (*run)(State *) = (void *)entry(c, c->first);
    return (int)run(state);
}

int function_run(Cache *c, const uint8_t *code, size_t len, State *s, uint64_t *flags) {
    return function_run_at(c, 0, code, len, s, flags);
}

static int run_image(Cache *c, uint64_t pc, const uint8_t *code, size_t len,
                     State *s, uint64_t *flags, int stack) {
    if (!len || len > MAX_FUNCTION || len - 1 > UINT64_MAX - pc)
        return -1;
    unsigned id = 0;
    for (unsigned i = 0; i < FUNCTION_SLOTS; i++) {
        FunctionSlot *candidate = &c->functions[i];
        if (candidate->length && candidate->pc == pc) {
            id = i;
            break;
        }
        if (candidate->used < c->functions[id].used)
            id = i;
    }
    FunctionSlot *slot = &c->functions[id];
    uint32_t *dst = entry(c, CACHE_SLOTS) + id * FUNCTION_WORDS;
    if (slot->pc == pc && slot->stack == stack && slot->length == len && !memcmp(code, slot->bytes, len)) {
        c->stats.hits++;
    } else {
        // Even an unsupported replacement retires the old image at this PC.
        if (slot->length && slot->pc == pc) {
            *slot = (FunctionSlot){0};
            c->stats.invalidations++;
        }
        uint32_t words[FUNCTION_WORDS];
        unsigned n = stack ? translate_stack(code, (unsigned)len, words) :
                             translate_function(code, (unsigned)len, words);
        if (!n)
            return -1;
        if (slot->length)
            c->stats.evictions++;
        publish(dst, words, n);
        slot->pc = pc;
        slot->stack = stack;
        slot->length = (unsigned)len;
        memcpy(slot->bytes, code, len);
        c->stats.translations++;
    }
    slot->used = ++c->clock;
    // ARM C represents !CF. Keep the low result byte for deferred parity.
    uint64_t f = *flags;
    s->nzcv = ((f & 0xc0) << 24) | ((~f & 1) << 29) | ((f & 0x800) << 17);
    s->result = !(f & 4);
    s->auxiliary = f & 16;
    unsigned (*run)(State *) = (void *)dst;
    int status = (int)run(s);
    if (!status) {
        uint64_t v = s->nzcv;
        *flags = (f & ~UINT64_C(0x8d5)) | ((v >> 24) & 0xc0) | ((~v >> 29) & 1) |
                 ((v >> 17) & 0x800) | (s->auxiliary & 16) |
                 (!__builtin_parity(s->result & 255) << 2);
    }
    return status;
}

int function_run_at(Cache *c, uint64_t pc, const uint8_t *code, size_t len,
                    State *s, uint64_t *flags) {
    return run_image(c, pc, code, len, s, flags, 0);
}

int stack_run_at(Cache *c, uint64_t pc, const uint8_t *code, size_t len,
                 State *s, uint64_t *flags) {
    State copy = *s;
    copy.code_pc = pc;
    int status = run_image(c, pc, code, len, &copy, flags, 1);
    if (!status)
        *s = copy;
    return status;
}
