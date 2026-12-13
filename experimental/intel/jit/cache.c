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

enum ImageMode { LEAF_IMAGE, STACK_IMAGE, LINKED_IMAGE };

typedef struct {
    uint64_t pc, used;
    unsigned length;
    enum ImageMode mode;
    LinkLayout link;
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
    unsigned linked_mask;
    FunctionSlot functions[FUNCTION_SLOTS];
};

enum {
    CALL_HUB = CACHE_SLOTS * MAX_WORDS + FUNCTION_SLOTS * FUNCTION_WORDS,
    RETURN_HUB = CALL_HUB + FUNCTION_SLOTS * 8 + 2,
    RETURN_WORDS = FUNCTION_SLOTS * (4 + 5 * (MAX_FUNCTION/2)) + 2,
    ARENA_BYTES = (RETURN_HUB + RETURN_WORDS) * sizeof(uint32_t)
};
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
            c->linked_mask = 0;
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

static uint32_t branch(const uint32_t *from, const uint32_t *to) {
    return 0x14000000 | ((unsigned)(to - from) & 0x3ffffff);
}

static int prepare(Cache *c, uint64_t pc, const uint8_t *code, size_t len, enum ImageMode mode) {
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
    if (slot->pc == pc && slot->mode == mode && slot->length == len && !memcmp(code, slot->bytes, len)) {
        c->stats.hits++;
    } else {
        c->linked_mask = 0;
        // Even an unsupported replacement retires the old image at this PC.
        if (slot->length && slot->pc == pc) {
            *slot = (FunctionSlot){0};
            c->stats.invalidations++;
        }
        uint32_t words[FUNCTION_WORDS];
        LinkLayout layout = {0};
        unsigned n = mode == LINKED_IMAGE ? translate_linked(code, (unsigned)len, words, &layout) :
                     mode == STACK_IMAGE ? translate_stack(code, (unsigned)len, words) :
                             translate_function(code, (unsigned)len, words);
        if (!n)
            return -1;
        if (slot->length)
            c->stats.evictions++;
        if (mode == LINKED_IMAGE) {
            if (layout.call_exit)
                words[layout.call_exit] = branch(dst + layout.call_exit, c->arena + CALL_HUB);
            words[layout.return_exit] = branch(dst + layout.return_exit, c->arena + RETURN_HUB);
            slot->link = layout;
        }
        publish(dst, words, n);
        slot->pc = pc;
        slot->mode = mode;
        slot->length = (unsigned)len;
        memcpy(slot->bytes, code, len);
        c->stats.translations++;
    }
    slot->used = ++c->clock;
    return (int)id;
}

typedef unsigned (*NativeFunction)(State *);

static NativeFunction native_entry(Cache *c, unsigned id) {
    return (void *)(entry(c, CACHE_SLOTS) + id * FUNCTION_WORDS);
}

static void import_flags(State *s, uint64_t f) {
    // ARM C represents !CF. Keep the low result byte for deferred parity.
    s->nzcv = ((f & 0xc0) << 24) | ((~f & 1) << 29) | ((f & 0x800) << 17);
    s->result = !(f & 4);
    s->auxiliary = f & 16;
}

static uint64_t export_flags(const State *s, uint64_t f) {
    uint64_t v = s->nzcv;
    return (f & ~UINT64_C(0x8d5)) | ((v >> 24) & 0xc0) | ((~v >> 29) & 1) |
           ((v >> 17) & 0x800) | (s->auxiliary & 16) |
           (!__builtin_parity(s->result & 255) << 2);
}

static int execute(Cache *c, unsigned id, State *s, uint64_t *flags) {
    import_flags(s, *flags);
    int status = (int)native_entry(c, id)(s);
    if (!status)
        *flags = export_flags(s, *flags);
    return status;
}

static int run_image(Cache *c, uint64_t pc, const uint8_t *code, size_t len,
                     State *s, uint64_t *flags, enum ImageMode mode) {
    int id = prepare(c, pc, code, len, mode);
    return id < 0 ? -1 : execute(c, (unsigned)id, s, flags);
}

int function_run_at(Cache *c, uint64_t pc, const uint8_t *code, size_t len,
                    State *s, uint64_t *flags) {
    return run_image(c, pc, code, len, s, flags, LEAF_IMAGE);
}

int stack_run_at(Cache *c, uint64_t pc, const uint8_t *code, size_t len,
                 State *s, uint64_t *flags) {
    State copy = *s;
    copy.code_pc = pc;
    int status = run_image(c, pc, code, len, &copy, flags, STACK_IMAGE);
    if (!status)
        *s = copy;
    return status;
}

// X12 holds a guest PC. Compare without disturbing NZCV and branch directly
// into the destination body, preserving the live stack, registers and fuel.
static void publish_hub(Cache *c, unsigned mask, int returning) {
    uint32_t words[RETURN_WORDS];
    uint32_t *hub = c->arena + (returning ? RETURN_HUB : CALL_HUB);
    unsigned n = 0;
    for (unsigned id = 0; id < FUNCTION_SLOTS; id++) {
        if (!(mask & (1u << id)))
            continue;
        FunctionSlot *slot = &c->functions[id];
        LinkLayout *link = &slot->link;
        uint32_t *dst = entry(c, CACHE_SLOTS) + id * FUNCTION_WORDS;
        // MOVZ/MOVK X13, guest base
        for (unsigned i = 0; i < 4; i++) {
            unsigned part = (slot->pc >> (16*i)) & 0xffff;
            words[n++] = (i ? 0xf280000d : 0xd280000d) | (i << 21) | (part << 5);
        }
        for (unsigned j = 0; j < (returning ? link->calls : 1); j++) {
            words[n++] = 0xcb0d018e; // SUB X14,X12,X13
            if (returning)
                words[n++] = 0xd10001ce | (link->resume[j].offset << 10);
            words[n++] = 0xb500006e; // CBNZ X14,+3
            words[n++] = 0xf900000d | ((offsetof(State, code_pc)/8) << 10);
            words[n] = branch(hub+n, dst + (returning ? link->resume[j].word : link->body));
            n++;
        }
    }
    words[n++] = 0x12800000; // no match, roll back
    words[n++] = 0xd65f03c0;
    publish(hub, words, n);
}

static int execute_linked(Cache *c, unsigned id, State *s, uint64_t *flags) {
    State copy = *s;
    copy.code_pc = c->functions[id].pc;
    int status = execute(c, id, &copy, flags);
    if (!status)
        *s = copy;
    return status;
}

// Only a complete, validated directory may be reused. Every replacement,
// eviction and overlapping invalidation clears the active mask.
static int lookup_linked(Cache *c, uint64_t pc) {
    for (unsigned id = 0; id < FUNCTION_SLOTS; id++) {
        if ((c->linked_mask & (1u << id)) && c->functions[id].pc == pc) {
            c->stats.hits++;
            return (int)id;
        }
    }
    return -1;
}

static int install_linked(Cache *c, const Image *images, unsigned count, uint64_t pc) {
    if (!count || count > FUNCTION_SLOTS)
        goto reject;
    unsigned mask = 0;
    int first = -1;
    for (unsigned i = 0; i < count; i++) {
        const Image *img = &images[i];
        for (unsigned j = 0; j < i; j++) {
            uint64_t other = images[j].pc;
            if (img->pc >= other ? img->pc - other < images[j].len :
                                   other - img->pc < img->len)
                goto reject;
        }
        // At most FUNCTION_SLOTS distinct PCs. LRU protects every slot
        // already touched in this request from subsequent evictions.
        int id = prepare(c, img->pc, img->code, img->len, LINKED_IMAGE);
        if (id < 0)
            goto reject;
        mask |= 1u << id;
        if (img->pc == pc)
            first = id;
    }
    if (first < 0)
        goto reject;
    if (mask != c->linked_mask) {
        publish_hub(c, mask, 0);
        publish_hub(c, mask, 1);
        c->linked_mask = mask;
        c->stats.links++;
    }
    return first;

reject:
    c->linked_mask = 0;
    return -1;
}

int linked_resume(Cache *c, uint64_t pc, State *s, uint64_t *flags) {
    int id = lookup_linked(c, pc);
    return id < 0 ? -1 : execute_linked(c, (unsigned)id, s, flags);
}

int linked_run(Cache *c, const Image *images, unsigned count, uint64_t pc,
               State *s, uint64_t *flags) {
    int id = install_linked(c, images, count, pc);
    return id < 0 ? -1 : execute_linked(c, (unsigned)id, s, flags);
}

int linked_batch(Cache *c, const Image *images, unsigned count, uint64_t pc,
                 unsigned limit, unsigned *done, State *s, uint64_t *flags) {
    *done = 0;
    if (!limit || limit > MAX_BATCH)
        return -1;
    int id = count ? install_linked(c, images, count, pc) : lookup_linked(c, pc);
    if (id < 0)
        return -1;

    // A single-threaded request cannot replace code mid-batch. Keep flags
    // in their native representation until the last balanced return.
    NativeFunction run = native_entry(c, (unsigned)id);
    int status = 0;
    for (unsigned i = 0; i < limit; i++) {
        State checkpoint = *s;
        if (!i)
            import_flags(s, *flags);
        s->code_pc = pc;
        status = (int)run(s);
        if (status) {
            *s = checkpoint;
            break;
        }
        *done = i+1;
    }
    if (*done)
        *flags = export_flags(s, *flags);
    return status;
}

int linked_slice(Cache *c, const Image *images, unsigned count, uint64_t pc,
                 unsigned limit, unsigned quantum, LinkedPoll poll, void *context,
                 unsigned *done, State *s, uint64_t *flags) {
    *done = 0;
    if (!quantum || quantum > MAX_BATCH)
        return -1;
    // Publish once before polling so an immediate invalidation or yield
    // cannot accidentally revive a previous directory on resume.
    if (limit && count && install_linked(c, images, count, pc) < 0)
        return -1;
    while (*done < limit) {
        if (poll && poll(context, *done))
            break;
        unsigned step = limit - *done;
        if (step > quantum)
            step = quantum;
        unsigned completed;
        // Re-resolve after the poll, which may have invalidated a slot.
        int status = linked_batch(c, NULL, 0, pc, step, &completed, s, flags);
        *done += completed;
        if (status)
            return status;
    }
    return 0;
}

int linked_chain(Cache *c, const Image *images, unsigned count, uint64_t anchor,
                 unsigned limit, LinkedSelect select_entry, void *context,
                 unsigned *done, State *s, uint64_t *flags) {
    *done = 0;
    if (!select_entry || !limit || limit > MAX_BATCH)
        return -1;
    if (count && install_linked(c, images, count, anchor) < 0)
        return -1;
    while (*done < limit) {
        uint64_t pc;
        if (select_entry(context, *done, s, *flags, &pc))
            break;
        // The selector may invalidate any part of the active directory.
        // Resolve only after it returns. Failed calls leave the frame intact.
        int status = linked_resume(c, pc, s, flags);
        if (status)
            return status;
        ++*done;
    }
    return 0;
}
