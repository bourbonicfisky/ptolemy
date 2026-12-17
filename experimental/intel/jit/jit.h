#pragma once
#include <stddef.h>
#include <stdint.h>

enum { MAX_CODE = 128, RAM_SIZE = 256, MAX_WORDS = 7 * MAX_CODE + 24 };

typedef struct {
    uint64_t gpr[16];
    uint8_t xmm[4][16];
    uint8_t ram[RAM_SIZE];
    uint64_t carry;
    uint64_t nzcv, result, auxiliary, code_pc;
} State;

// Supported Clang leaf epilogue: DEC RCX/RSI / JNZ rel8 / RET.
// The caller handles the outer call and return at the handoff boundary.
static inline int leaf_exit(const uint8_t *p, size_t len) {
    return len >= 6 && p[len-6] == 0x48 && p[len-5] == 0xff &&
           (p[len-4] == 0xc9 || p[len-4] == 0xce) && p[len-3] == 0x75 && p[len-1] == 0xc3;
}

static inline unsigned counter_reg(const uint8_t *p, size_t len) {
    return leaf_exit(p, len) && p[len-4] == 0xce ? 6 : 1;
}

typedef struct {
    uint8_t offset_plus_one; // zero outside a translated memory instruction
    uint8_t mov_length;      // zero unless an interpreter exit is safe
    uint8_t linked_flags;    // first iteration inherits W11/W16/X17
} HVFFault;

#ifdef PT_HVF_TEST
// Both output arrays must hold MAX_WORDS entries. Only for hvf-pages.c.
size_t translate_hvf(const uint8_t *, size_t, uint32_t *, HVFFault *);
// A register arithmetic prefix followed by a counted loop at split.
size_t translate_hvf_pair(const uint8_t *, size_t, unsigned split, uint32_t *, HVFFault *);
#endif

enum { ENTRY_LOADS = 4 };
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

// Whole leaf functions have a separate cache and a bounded back-edge budget.
enum { FUNCTION_SLOTS = 4, MAX_FUNCTION = 192, FUNCTION_WORDS = 16 * MAX_FUNCTION + 40 };
unsigned translate_function(const uint8_t *, unsigned, uint32_t *);
int function_run(Cache *, const uint8_t *, size_t, State *, uint64_t *flags);
int function_run_at(Cache *, uint64_t pc, const uint8_t *, size_t, State *, uint64_t *flags);
void function_invalidate(Cache *, uint64_t pc, uint64_t length);

unsigned translate_stack(const uint8_t *, unsigned, uint32_t *);
int stack_run_at(Cache *, uint64_t pc, const uint8_t *, size_t, State *, uint64_t *flags);

// A linked request supplies the complete set of currently visible images.
typedef struct {
    uint64_t pc;
    unsigned len;
    uint8_t code[MAX_FUNCTION];
} Image;

typedef struct {
    unsigned body, calls, call_exit, return_exit;
    struct { unsigned offset, word; } resume[MAX_FUNCTION/2];
} LinkLayout;

unsigned translate_linked(const uint8_t *, unsigned, uint32_t *, LinkLayout *);
int linked_run(Cache *, const Image *, unsigned, uint64_t pc, State *, uint64_t *flags);
// Reuse only while guest code and visibility remain unchanged.
int linked_resume(Cache *, uint64_t pc, State *, uint64_t *flags);

// Count zero reuses the active directory. On a stop, state and flags
// reflect exactly *done complete invocations at the given entry.
enum { MAX_BATCH = 64 };
int linked_batch(Cache *, const Image *, unsigned count, uint64_t pc,
                 unsigned limit, unsigned *done, State *, uint64_t *flags);

// Execute repeated calls in-process, with a bounded interval between host
// polls. A nonzero poll result yields before the next group. On return,
// done counts committed calls, including on a fault or voluntary yield.
typedef int (*LinkedPoll)(void *context, unsigned done);
int linked_slice(Cache *, const Image *, unsigned count, uint64_t pc,
                 unsigned limit, unsigned quantum, LinkedPoll, void *context,
                 unsigned *done, State *, uint64_t *flags);

// Select each entry from the last committed frame. A nonzero selector
// result yields before that call. The anchor identifies a directory member.
typedef int (*LinkedSelect)(void *, unsigned, const State *, uint64_t flags, uint64_t *pc);
int linked_chain(Cache *, const Image *, unsigned count, uint64_t anchor,
                 unsigned limit, LinkedSelect, void *context, unsigned *done,
                 State *, uint64_t *flags);
