// Reuse one executable arena across input changes. Verify results as well
// as counters so a stale direct branch cannot silently pass a hit test.
#include "jit.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ADD RAX,RBX / JMP +0 / XOR RAX,RDX / JMP +0 / counted ADD RAX,R8
static const uint8_t chain[] = {
    0x48,0x01,0xd8, 0xeb,0, 0x48,0x31,0xd0, 0xeb,0,
    0x4c,0x01,0xc0, 0x48,0x83,0xe9,1, 0x75,0xf7
};
static const State seed = {.gpr = {10, 2, 5, 3, [8] = 2}};

static void expect(Cache *c, const uint8_t *code, size_t len, uint64_t value) {
    State s = seed;
    assert(cache_run(c, code, len, &s) == 0);
    assert(s.gpr[0] == value && !s.gpr[1]);
}

static void changes(Cache *c) {
    uint8_t buf[sizeof chain];
    memcpy(buf, chain, sizeof buf);
    expect(c, buf, sizeof buf, 12);
    Stats t = cache_stats(c);
    assert(t.translations == 3 && t.links == 2 && !t.hits);
    State s = seed;
    s.gpr[1] = 10;
    assert(!cache_run(c, buf, sizeof buf, &s) && s.gpr[0] == 28);
    t = cache_stats(c);
    assert(t.hits == 3 && t.translations == 3 && t.links == 2);

    buf[6] = 0x29; // SUB replaces XOR in the middle
    buf[2] = 0xd0; // ADD RAX,RDX
    expect(c, buf, sizeof buf, 14);
    t = cache_stats(c);
    assert(t.translations == 5 && t.invalidations == 2 && t.links == 4);
    buf[11] = 0x29; // final ADD becomes SUB
    expect(c, buf, sizeof buf, 6);
    assert(cache_stats(c).links == 5);
    cache_invalidate(c, 4, 2); // overlaps the first two blocks
    cache_invalidate(c, 10, 0);
    expect(c, buf, sizeof buf, 6);
    t = cache_stats(c);
    assert(t.translations == 8 && t.invalidations == 5 && t.links == 7);

    // Invalid replacements and truncated destinations must fail before entry.
    buf[11] = 0xff;
    s = seed;
    assert(cache_run(c, buf, sizeof buf, &s) == -1);
    assert(!memcmp(&seed, &s, sizeof s));
    expect(c, chain, sizeof chain, 12);
    assert(cache_run(c, chain, sizeof chain - 1, &s) == -1);
    assert(cache_run(c, chain, 12, &s) == -1);
    assert(cache_run(c, chain, 5, &s) == -1);
    expect(c, chain, sizeof chain, 12);
    memcpy(buf, chain, sizeof buf);
    buf[4] = 5; // skip second block
    expect(c, buf, sizeof buf, 17);
    buf[4] = 127;
    assert(cache_run(c, buf, sizeof buf, &s) == -1);
    buf[4] = 0xfb;
    assert(cache_run(c, buf, sizeof buf, &s) == -1);
    // The same fault has a different offset when reached through a link.
    memcpy(buf, chain, sizeof buf);
    buf[10] = 0x48;
    buf[11] = 0x8b;
    buf[12] = 0x03;
    assert(cache_run(c, buf, sizeof buf, &s) == 11);
    assert(cache_run(c, buf + 10, sizeof buf - 10, &s) == 1);
}

static void diamond(Cache *c) {
    // CMP RAX,RBX / JB alternate / ADD RAX,RDX / JMP join /
    // alternate: SUB RAX,RDX / join: counted ADD RAX,R8
    uint8_t code[] = {0x48,0x39,0xd8, 0x72,5, 0x48,0x01,0xd0, 0xeb,3,
                      0x48,0x29,0xd0, 0x4c,0x01,0xc0, 0x48,0x83,0xe9,1,0x75,0xf7};
    cache_invalidate(c, 0, MAX_CODE);
    expect(c, code, sizeof code, 19);
    State alt = seed;
    alt.gpr[0] = 2;
    State s = alt;
    assert(!cache_run(c, code, sizeof code, &s) && s.gpr[0] == 1);
    Stats t = cache_stats(c);
    code[11] = 0x01; // replace the untaken arm first
    expect(c, code, sizeof code, 19);
    assert(cache_stats(c).translations == t.translations + 1);
    s = alt;
    assert(!cache_run(c, code, sizeof code, &s) && s.gpr[0] == 11);
    code[6] = 0x29;
    expect(c, code, sizeof code, 9);
    t = cache_stats(c);
    cache_invalidate(c, 14, 1); // both predecessors must relink
    expect(c, code, sizeof code, 9);
    assert(cache_stats(c).links == t.links + 2);
    code[4] = 1; // splits the following REX-prefixed instruction
    s = seed;
    assert(cache_run(c, code, sizeof code, &s) == -1);
    code[4] = 5;
    code[1] = 0x89; // MOV no longer supplies the condition
    assert(cache_run(c, code, sizeof code, &s) == -1);
    code[1] = 0x39;
    code[11] = 0xff; // reject even if the current input skips this arm
    assert(cache_run(c, code, sizeof code, &s) == -1);

    uint8_t full[MAX_CODE];
    memcpy(full, "\x39\xd8", 2); // CMP EAX,EBX
    for (unsigned i = 2; i < 120; i += 2)
        memcpy(full + i, "\x74\x00", 2); // both links share a destination
    memcpy(full + 120, "\x01\xd8\x48\x83\xe9\x01\x75\xf8", 8);
    expect(c, full, sizeof full, 16);
    cache_invalidate(c, 4, 2);
    expect(c, full, sizeof full, 16);
}

static void leaf_returns(Cache *c) {
    // ADD RAX,RBX / DEC RCX / JNZ / RET. DEC must preserve both
    // possible carry values on repeated dispatch of the same bytes.
    uint8_t code[] = {0x48,0x01,0xd8, 0x48,0xff,0xc9, 0x75,0xf8,0xc3};
    State s = seed;
    s.gpr[0] = UINT64_MAX - 5;
    assert(!cache_run(c, code, sizeof code, &s) && s.carry == 1 && !s.gpr[0]);
    s.gpr[1] = 1;
    assert(!cache_run(c, code, sizeof code, &s) && !s.carry && s.gpr[0] == 3);
    s = seed;
    code[1] = 0x89; // MOV leaves carry undefined at entry
    assert(cache_run(c, code, sizeof code, &s) == -1);
    code[1] = 0x01;
    code[7] = 0xff; // malformed loop target
    assert(cache_run(c, code, sizeof code, &s) == -1);
    code[7] = 0xf8;
    code[8] = 0xc2; // RET with stack adjustment is unsupported
    assert(cache_run(c, code, sizeof code, &s) == -1);
    assert(!memcmp(&s, &seed, sizeof s));
}

static void ordinary_arguments(Cache *c) {
    // MOV RAX,RDX / IMUL RAX,[RDI+RSI*8-8] / DEC RSI / JNZ / RET.
    uint8_t product[] = {0x48,0x89,0xd0, 0x48,0x0f,0xaf,0x44,0xf7,0xf8,
                         0x48,0xff,0xce,0x75,0xf5,0xc3};
    const int64_t factors[] = {0, 1, -1, 2, -3, INT64_MIN, INT64_MAX};
    for (unsigned i = 0; i < sizeof factors / sizeof *factors; i++) {
        for (unsigned j = 0; j < sizeof factors / sizeof *factors; j++) {
            State s = {.gpr = {[2] = factors[i], [6] = 1, [7] = 0x60f8}};
            memcpy(s.ram + RAM_SIZE - 8, &factors[j], 8);
            __int128 exact = (__int128)factors[i] * factors[j];
            assert(!cache_run(c, product, sizeof product, &s));
            assert(s.gpr[0] == (uint64_t)exact && s.gpr[6] == 0);
            assert(s.carry == (exact > INT64_MAX || exact < INT64_MIN));
        }
    }
    State s = {.gpr = {[6] = 1, [7] = 0x60f9}};
    assert(cache_run(c, product, sizeof product, &s) == 4);
    s.gpr[6] = 0;
    assert(cache_run(c, product, sizeof product, &s) == -1);
    s.gpr[6] = 100000001;
    assert(cache_run(c, product, sizeof product, &s) == -1);

    // A prefix may overwrite RSI only while RCX is the counter.
    // Changing just the footer must cause that prefix to be revalidated.
    uint8_t switched[] = {0x48,0x89,0xd6, 0x48,0x01,0xd8, 0x48,0xff,0xc9,0x75,0xf8,0xc3};
    expect(c, switched, sizeof switched, 16);
    switched[8] = 0xce;
    s = seed;
    s.gpr[6] = 1;
    assert(cache_run(c, switched, sizeof switched, &s) == -1);
    switched[2] = 0xd1; // MOV RCX,RDX, now legal
    assert(!cache_run(c, switched, sizeof switched, &s));
    assert(s.gpr[0] == 13 && s.gpr[1] == 5 && !s.gpr[6]);
    switched[8] = 0xc9;
    assert(cache_run(c, switched, sizeof switched, &s) == -1);

    // Deliberately unsupported register IMUL and a write to the counter.
    uint8_t reg[] = {0x48,0x0f,0xaf,0xc3, 0x48,0xff,0xc9,0x75,0xf7,0xc3};
    assert(cache_run(c, reg, sizeof reg, &s) == -1);
    product[6] = 0x74; // IMUL RSI,[RDI+RSI*8-8]
    s.gpr[6] = 1;
    assert(cache_run(c, product, sizeof product, &s) == -1);
}

static void pressure(Cache *c) {
    uint8_t buf[MAX_CODE];
    for (unsigned round = 0; round < 3; ++round) {
        for (unsigned gap = 0; gap <= MAX_CODE - sizeof chain; ++gap) {
            memcpy(buf, chain, 5);
            buf[4] = gap;
            memset(buf + 5, 0xcc, gap);
            memcpy(buf + 5 + gap, chain + 5, sizeof chain - 5);
            expect(c, buf, sizeof chain + gap, 12);
        }
    }
    assert(cache_stats(c).evictions > CACHE_SLOTS);
    // Linear chain with two-byte ADD EAX,EBX and JMP +0.
    for (unsigned i = 0; i < 120; i += 4)
        memcpy(buf + i, "\x01\xd8\xeb\x00", 4);
    memcpy(buf + 120, "\x01\xd8\x48\x83\xe9\x01\x75\xf8", 8);
    expect(c, buf, sizeof buf, 106);
    expect(c, buf, sizeof buf, 106);
    buf[121] = 0xd0;
    expect(c, buf, sizeof buf, 110);
}

static int compare(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void measure(Cache *c) {
    enum { TRIALS = 101, REPEATS = 1000 };
    uint64_t cold[TRIALS], warm[TRIALS];
    for (int i = 0; i < TRIALS; ++i) {
        cache_invalidate(c, 0, MAX_CODE);
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        expect(c, chain, sizeof chain, 12);
        cold[i] = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
        start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        for (int j = 0; j < REPEATS; ++j)
            expect(c, chain, sizeof chain, 12);
        warm[i] = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
    }
    qsort(cold, TRIALS, sizeof *cold, compare);
    qsort(warm, TRIALS, sizeof *warm, compare);
    printf("Three blocks: cold %" PRIu64 " ns, warm %.1f ns per dispatch\n",
           cold[TRIALS/2], (double)warm[TRIALS/2] / REPEATS);
}

static void optimized_functions(Cache *c) {
    State s = seed;
    uint64_t f = 0xad7;
    uint8_t code[MAX_FUNCTION] = {0};
    memset(code, 0x90, sizeof code);
    code[MAX_FUNCTION-1] = 0xc3;
    assert(function_run(c, code, sizeof code, &s, &f) == 0 && f == 0xad7);
    Stats before = cache_stats(c);
    assert(function_run(c, code, sizeof code, &s, &f) == 0);
    assert(cache_stats(c).hits == before.hits+1);
    cache_invalidate(c, MAX_FUNCTION-1, 1);
    assert(function_run(c, code, sizeof code, &s, &f) == 0);
    assert(cache_stats(c).translations == before.translations+1);
    code[MAX_FUNCTION-1] = 0x90;
    assert(function_run(c, code, sizeof code, &s, &f) < 0);
    assert(function_run(c, code, MAX_FUNCTION+1, &s, &f) < 0);
    const uint8_t middle[] = {0xeb,1,0x48,0x89,0xd0,0xc3};
    const uint8_t outside[] = {0x74,1,0xc3};
    const uint8_t spin[] = {0x48,0x89,0xd0,0xeb,0xfe,0xc3};
    assert(function_run(c, middle, sizeof middle, &s, &f) < 0);
    assert(function_run(c, outside, sizeof outside, &s, &f) < 0);
    assert(function_run(c, spin, sizeof spin, &s, &f) < 0);
    assert(s.gpr[0] == 10 && f == 0xad7);

    const uint8_t load[] = {0x90,0xf3,0x0f,0x6f,0x1f,0xc3};
    s.gpr[7] = 0x60f0;
    s.ram[255] = 123;
    assert(function_run(c, load, sizeof load, &s, &f) == 0 && s.xmm[3][15] == 123);
    s.gpr[7]++;
    assert(function_run(c, load, sizeof load, &s, &f) == 2);
    s.gpr[7] = 0x5fff;
    assert(function_run(c, load, sizeof load, &s, &f) == 2);
    for (unsigned i = 0; i < sizeof load; i++)
        assert(function_run(c, load, i, &s, &f) < 0);

    uint8_t literal[32] = {0x66,0x0f,0xc6,5,7,0,0,0,2,0xc3,[31]=42};
    assert(function_run(c, literal, sizeof literal, &s, &f) == 0 && s.xmm[0][15] == 42);
    literal[31] = 13;
    assert(function_run(c, literal, sizeof literal, &s, &f) == 0 && s.xmm[0][15] == 13);
    literal[4]++;
    assert(function_run(c, literal, sizeof literal, &s, &f) < 0);
    literal[4]--;
    literal[9] = 0xeb;
    literal[10] = 5; // target is data
    literal[11] = 0xc3;
    assert(function_run(c, literal, sizeof literal, &s, &f) < 0);

    const uint8_t dec[] = {0x48,0xff,0xc8,0xc3};
    for (unsigned carry = 0; carry < 2; carry++) {
        f = 2 | carry;
        s.gpr[0] = 0;
        assert(function_run(c, dec, sizeof dec, &s, &f) == 0);
        assert(s.gpr[0] == UINT64_MAX && f == (0x96 | carry));
    }
}

// Check 64-bit identity, overlapping ranges and exact LRU counters independently
// from the guest's observed compile/hit responses.
static void function_addresses(void) {
    Cache *c = cache_create();
    assert(c);
    State state = seed;
    uint64_t flags = 2;
    const uint8_t code[] = {0x90, 0xc3};
    const uint8_t invalid[] = {0xcc, 0xc3};
    const uint64_t high = UINT64_C(0xffffffff00009000);
    const uint64_t pcs[] = {0x9000, high, high+2, UINT64_MAX-1};
    _Static_assert(sizeof pcs / sizeof *pcs == FUNCTION_SLOTS, "test fills the cache");
    for (unsigned i = 0; i < FUNCTION_SLOTS; i++)
        assert(!function_run_at(c, pcs[i], code, sizeof code, &state, &flags));
    assert(cache_stats(c).translations == FUNCTION_SLOTS);
    assert(function_run_at(c, UINT64_MAX, code, sizeof code, &state, &flags) < 0);
    assert(!function_run_at(c, pcs[0], code, sizeof code, &state, &flags));
    assert(cache_stats(c).hits == 1);
    // Invalid code at a new PC must not evict a working entry.
    assert(function_run_at(c, 0x8000, invalid, sizeof invalid, &state, &flags) < 0);
    assert(!cache_stats(c).evictions);
    assert(!function_run_at(c, 0x8000, code, sizeof code, &state, &flags));
    assert(cache_stats(c).evictions == 1);
    assert(!function_run_at(c, pcs[0], code, sizeof code, &state, &flags));
    assert(cache_stats(c).hits == 2);
    assert(!function_run_at(c, high, code, sizeof code, &state, &flags));
    assert(cache_stats(c).evictions == 2);
    function_invalidate(c, high+2, 1);
    function_invalidate(c, high, 0);
    assert(!cache_stats(c).invalidations);
    function_invalidate(c, UINT64_MAX, 1);
    assert(cache_stats(c).invalidations == 1);
    assert(!function_run_at(c, high+2, code, sizeof code, &state, &flags));
    function_invalidate(c, high+1, 2);
    assert(cache_stats(c).invalidations == 3);
    assert(!function_run_at(c, pcs[0], code, sizeof code, &state, &flags));
    assert(cache_stats(c).hits == 3);
    assert(function_run_at(c, pcs[0], invalid, sizeof invalid, &state, &flags) < 0);
    assert(cache_stats(c).invalidations == 4);
    assert(!function_run_at(c, pcs[0], code, sizeof code, &state, &flags));
    assert(cache_stats(c).translations == FUNCTION_SLOTS+4);
    cache_destroy(c);
}

static void stack_calls(Cache *c) {
    const uint64_t pc = UINT64_C(0xffffffff00009000);
    State s = seed;
    uint64_t flags = 0xad7;
    const uint8_t call[] = {0xe8,1,0,0,0,0xc3,0x41,0x50,0x41,0x59,0xc3};
    // CALL pushes a full guest address. PUSH R8 / POP R9 round-trip data.
    assert(!stack_run_at(c, pc, call, sizeof call, &s, &flags));
    assert(s.gpr[9] == seed.gpr[8] && flags == 0xad7);
    uint64_t saved[2];
    memcpy(saved, s.ram+232, sizeof saved);
    assert(saved[0] == seed.gpr[8] && saved[1] == pc+5);
    assert(function_run_at(c, pc, call, sizeof call, &s, &flags) < 0);
    assert(!stack_run_at(c, pc, call, sizeof call, &s, &flags));

    // Failure must roll back the entire private frame, including stack writes.
    State original = s;
    const uint8_t underflow[] = {0x58,0xc3};
    const uint8_t data_ret[] = {0x50,0xc3};
    const uint8_t pop_pc[] = {0xe8,1,0,0,0,0xc3,0x58,0xc3};
    const uint8_t recurse[] = {0xe8,0xfb,0xff,0xff,0xff,0xc3};
    const uint8_t load_fault[] = {0x50,0x48,0x8b,0x07,0x58,0xc3};
    const uint8_t truncated[] = {0xe8,1,0,0,0,0xc3,0xc3};
    const uint8_t middle[] = {0xe8,0xfd,0xff,0xff,0xff,0xc3};
    const uint8_t outside[] = {0xe8,1,0,0,0,0xc3};
    const uint8_t rsp[] = {0x54,0x58,0xc3};
    const uint8_t loop[] = {0xe8,2,0,0,0,0xeb,0xf9,0xc3};
    assert(stack_run_at(c, pc, underflow, sizeof underflow, &s, &flags) == 1);
    assert(stack_run_at(c, pc, data_ret, sizeof data_ret, &s, &flags) == 2);
    assert(stack_run_at(c, pc, pop_pc, sizeof pop_pc, &s, &flags) == 7);
    assert(stack_run_at(c, pc, recurse, sizeof recurse, &s, &flags) == 1);
    assert(stack_run_at(c, pc, load_fault, sizeof load_fault, &s, &flags) == 2);
    assert(stack_run_at(c, pc, middle, sizeof middle, &s, &flags) < 0);
    assert(stack_run_at(c, pc, outside, sizeof outside, &s, &flags) < 0);
    assert(stack_run_at(c, pc, rsp, sizeof rsp, &s, &flags) < 0);
    assert(stack_run_at(c, pc, loop, sizeof loop, &s, &flags) < 0);
    for (unsigned n = 0; n < sizeof truncated; n++)
        assert(stack_run_at(c, pc, truncated, n, &s, &flags) < 0);
    assert(flags == 0xad7 && !memcmp(&s, &original, sizeof s));
}

static void stack_locals(Cache *c) {
    const uint64_t pc = 0x9000;
    State s = seed, original = s;
    uint64_t flags = 0xad7;
    // First store is valid. The second would overwrite the outer return.
    const uint8_t overwrite[] = {0x48,0x83,0xec,8, 0x48,0x89,4,0x24,
                                 0x48,0x89,0x44,0x24,8, 0x48,0x83,0xc4,8, 0xc3};
    assert(stack_run_at(c, pc, overwrite, sizeof overwrite, &s, &flags) == 9);
    // A child cannot reach through its saved PC into the caller's data.
    const uint8_t cross[] = {0x50, 0xe8,2,0,0,0, 0x58,0xc3,
                             0x48,0x8b,0x44,0x24,8, 0xc3};
    assert(stack_run_at(c, pc, cross, sizeof cross, &s, &flags) == 9);
    const uint8_t release_pc[] = {0xe8,1,0,0,0,0xc3, 0x48,0x83,0xc4,8,0xc3};
    assert(stack_run_at(c, pc, release_pc, sizeof release_pc, &s, &flags) == 7);
    const uint8_t overflow[] = {0x50,0x48,0x83,0xec,120,0xc3};
    assert(stack_run_at(c, pc, overflow, sizeof overflow, &s, &flags) == 2);
    const uint8_t misaligned[] = {0x48,0x8b,0x44,0x24,0xff,0xc3};
    const uint8_t indexed[] = {0x48,0x89,0x44,0x04,8,0xc3};
    const uint8_t fractional[] = {0x48,0x83,0xec,4,0xc3};
    assert(stack_run_at(c, pc, misaligned, sizeof misaligned, &s, &flags) < 0);
    assert(stack_run_at(c, pc, indexed, sizeof indexed, &s, &flags) < 0);
    assert(stack_run_at(c, pc, fractional, sizeof fractional, &s, &flags) < 0);
    assert(flags == 0xad7 && !memcmp(&s, &original, sizeof s));

    // A copied address is stale once its slot has been released.
    const uint8_t stale[] = {0x50,0x48,0x89,0xe0,0x59,0x48,0x89,0x38,0xc3};
    assert(stack_run_at(c, pc, stale, sizeof stale, &s, &flags) == 6);
    const uint8_t alias_pc[] = {0x48,0x89,0xe0,0x48,0x89,0x38,0xc3};
    assert(stack_run_at(c, pc, alias_pc, sizeof alias_pc, &s, &flags) == 4);
    const uint8_t indirect[] = {0x50,0x48,0x89,0x38,0x59,0xc3};
    for (unsigned i = 0; i < RAM_SIZE; i++) {
        State trial = s;
        trial.gpr[0] = 0x6000 + i;
        trial.gpr[7] = UINT64_C(0xdeadbeef12345678);
        State before = trial;
        int status = stack_run_at(c, pc, indirect, sizeof indirect, &trial, &flags);
        if (i == 240) {
            assert(status == 0 && trial.gpr[1] == trial.gpr[7]);
        } else {
            assert(status == 2 && !memcmp(&trial, &before, sizeof trial));
        }
        assert(flags == 0xad7);
    }
    assert(!memcmp(&s, &original, sizeof s));

    // Bad frame pointers cannot discard a return PC or escape the stack.
    const uint8_t leave[] = {0x50,0x51,0xc9,0xc3};
    const uint8_t nested[] = {0x55,0x48,0x89,0xe5,0xe8,2,0,0,0,0x5d,0xc3,0xc9,0xc3};
    assert(stack_run_at(c, pc, nested, sizeof nested, &s, &flags) == 12);
    assert(flags == 0xad7 && !memcmp(&s, &original, sizeof s));
    const uint64_t invalid[] = {0,0x6080,0x60e0,0x60ef,0x60f8,0x6100,
                                UINT64_C(0xffffffff000060f0),UINT64_MAX};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        State trial = s;
        trial.gpr[5] = invalid[i];
        State before = trial;
        assert(stack_run_at(c, pc, leave, sizeof leave, &trial, &flags) == 3);
        assert(flags == 0xad7 && !memcmp(&trial, &before, sizeof trial));
    }

    // POP preserves the SUB flags. 0x60f8 - 16 = 0x60e8 (even parity).
    const uint8_t sub[] = {0x48,0x83,0xec,16,0x58,0x59,0xc3};
    assert(!stack_run_at(c, pc, sub, sizeof sub, &s, &flags));
    assert(flags == 0x206);
    assert(function_run_at(c, pc, sub, sizeof sub, &s, &flags) < 0);
}

static void indirect_calls(Cache *c) {
    uint64_t pc = UINT64_C(0xffffffff00009000), flags = 0xad7;
    // CALL R8 / RET / MOV RAX,RDX / RET. A target may change on a hit.
    const uint8_t code[] = {0x41,0xff,0xd0,0xc3,0x48,0x89,0xd0,0xc3};
    State s = seed;
    s.gpr[8] = pc+4;
    assert(!stack_run_at(c, pc, code, sizeof code, &s, &flags));
    uint64_t saved;
    memcpy(&saved, s.ram+240, 8);
    assert(saved == pc+3 && s.gpr[0] == seed.gpr[2] && flags == 0xad7);
    Stats before = cache_stats(c);
    uint64_t invalid[] = {0, pc-1, pc+2, pc+5, pc+6, pc+8, 0x9004, UINT64_MAX};
    for (unsigned j = 0; j < sizeof invalid / sizeof *invalid; j++) {
        s = seed;
        s.gpr[8] = invalid[j];
        State original = s;
        assert(stack_run_at(c, pc, code, sizeof code, &s, &flags) < 0);
        assert(flags == 0xad7 && !memcmp(&s, &original, sizeof s));
    }
    s = seed;
    s.gpr[8] = pc+7;
    assert(!stack_run_at(c, pc, code, sizeof code, &s, &flags));
    assert(s.gpr[0] == seed.gpr[0] && cache_stats(c).translations == before.translations);
    assert(function_run_at(c, pc, code, sizeof code, &s, &flags) < 0);

    // The callback pointer lives on the stack before CALL changes RSP.
    const uint8_t rsp[] = {0x50,0xff,0x14,0x24,0x59,0xc3,0x48,0x89,0xd0,0xc3};
    s.gpr[0] = pc+6;
    assert(!stack_run_at(c, pc, rsp, sizeof rsp, &s, &flags));
    assert(s.gpr[1] == pc+6 && s.gpr[0] == seed.gpr[2] && flags == 0xad7);
    const uint8_t rbp[] = {0x55,0x48,0x89,0xe5,0x50,0xff,0x55,0xf8,0xc9,0xc3,
                           0x48,0x89,0xd0,0xc3};
    s.gpr[0] = pc+10;
    assert(!stack_run_at(c, pc, rbp, sizeof rbp, &s, &flags));
    assert(s.gpr[0] == seed.gpr[2] && flags == 0xad7);

    // CALL [RDI+RSI*8] at the last complete pointer, then one byte past it.
    const uint8_t table[] = {0xff,0x14,0xf7,0xc3,0x48,0x89,0xd0,0xc3};
    s = seed;
    s.gpr[7] = 0x6000;
    s.gpr[6] = 31;
    uint64_t pointer = pc+4;
    memcpy(s.ram+248, &pointer, 8);
    assert(!stack_run_at(c, pc, table, sizeof table, &s, &flags));
    assert(s.gpr[0] == seed.gpr[2] && flags == 0xad7);
    s.gpr[7]++;
    State original = s;
    assert(stack_run_at(c, pc, table, sizeof table, &s, &flags) == 1);
    assert(flags == 0xad7 && !memcmp(&s, &original, sizeof s));

    // Indirect tail loops consume fuel. Recursive indirect calls hit the
    // bounded guest stack without using host recursion.
    const uint8_t jump[] = {0xff,0xe0,0xc3};
    s.gpr[0] = s.gpr[8] = pc;
    original = s;
    assert(stack_run_at(c, pc, jump, sizeof jump, &s, &flags) < 0);
    assert(stack_run_at(c, pc, code, sizeof code, &s, &flags) == 1);
    assert(flags == 0xad7 && !memcmp(&s, &original, sizeof s));

    // More call sites than the rel32-only decoder previously accommodated.
    uint8_t dense[MAX_FUNCTION];
    for (unsigned i = 0; i < MAX_FUNCTION-2; i += 2) {
        dense[i] = 0xff;
        dense[i+1] = 0xd0;
    }
    dense[MAX_FUNCTION-2] = 0x90;
    dense[MAX_FUNCTION-1] = 0xc3;
    s.gpr[0] = pc+MAX_FUNCTION-1;
    assert(!stack_run_at(c, pc, dense, sizeof dense, &s, &flags));
    memcpy(&saved, s.ram+240, 8);
    assert(saved == pc+MAX_FUNCTION-2 && flags == 0xad7);
    for (unsigned len = 0; len < sizeof dense; len++)
        assert(stack_run_at(c, pc, dense, len, &s, &flags) < 0);
}

static void direct_exit(Cache *c) {
    // The number of local NOP labels must not grow the external CALL path.
    uint8_t padded[MAX_FUNCTION];
    memset(padded, 0x90, sizeof padded);
    memcpy(padded, (uint8_t[]){0xe8,0xfb,0,0,0,0xc3}, 6);
    padded[MAX_FUNCTION-1] = 0xc3;
    LinkLayout layout;
    uint32_t words[FUNCTION_WORDS];
    unsigned short_size = translate_linked(padded, 6, words, &layout);
    padded[5] = 0x90;
    unsigned long_size = translate_linked(padded, sizeof padded, words, &layout);
    assert(short_size && long_size == short_size && layout.call_exit);

    // Direct external CALL, then indirect local or external CALL in one body.
    Image mixed[] = {
        {0x9000, 8, {0xe8,0xfb,0,0,0,0xff,0xd6,0xc3}},
        {0x9100, 5, {0x48,0x8d,0x40,1,0xc3}},
    };
    uint64_t flags = 2;
    State s = seed;
    s.gpr[6] = 0x9007;
    assert(!linked_run(c, mixed, 2, 0x9000, &s, &flags));
    assert(s.gpr[0] == seed.gpr[0]+1);
    s.gpr[6] = 0x9100;
    assert(!linked_run(c, mixed, 2, 0x9000, &s, &flags));
    assert(s.gpr[0] == seed.gpr[0]+3);
}

static void linked_calls(Cache *c) {
    uint64_t pc = UINT64_C(0xffffffff00009000), flags = 0xad7;
    // CALL R8 / RET, then MOV RAX,RDX / RET at a distinct 64-bit base.
    Image images[4] = {
        {pc, 4, {0x41,0xff,0xd0,0xc3}},
        {0x100009000, 4, {0x48,0x89,0xd0,0xc3}},
        {pc+256, 1, {0xc3}},
        {pc+512, 1, {0xc3}},
    };
    State initial = seed;
    initial.gpr[8] = images[1].pc;
    State s = initial;
    assert(!linked_run(c, images, 4, pc, &s, &flags));
    uint64_t saved;
    memcpy(&saved, s.ram+240, 8);
    assert(saved == pc+3 && s.gpr[0] == seed.gpr[2] && flags == 0xad7);
    Stats before = cache_stats(c);
    assert(!linked_run(c, images, 4, pc, &s, &flags));
    assert(cache_stats(c).links == before.links && cache_stats(c).hits == before.hits+4);

    // A warm slot outside this request cannot be a callee. Nor can a
    // decoded RET inside another image be used as an external entry.
    s = initial;
    assert(linked_run(c, images, 1, pc, &s, &flags) < 0);
    assert(!memcmp(&s, &initial, sizeof s));
    s.gpr[8] += 3;
    assert(linked_run(c, images, 4, pc, &s, &flags) < 0);
    assert(linked_run(c, images, 4, pc+3, &s, &flags) < 0);
    assert(cache_stats(c).translations == before.translations);

    // Recompile just the changed callee. Unsupported bytes retire it too.
    s = initial;
    images[1].code[2] = 0xd8; // MOV RAX,RBX
    assert(!linked_run(c, images, 4, pc, &s, &flags));
    assert(s.gpr[0] == seed.gpr[3] && cache_stats(c).translations == before.translations+1);
    images[1].code[0] = 0xcc;
    s = initial;
    assert(linked_run(c, images, 4, pc, &s, &flags) < 0);
    assert(!memcmp(&s, &initial, sizeof s) && flags == 0xad7);
    images[1].code[0] = 0x48;
    assert(!linked_run(c, images, 4, pc, &s, &flags));
    function_invalidate(c, images[1].pc+4, 1);
    assert(!linked_resume(c, pc, &s, &flags));
    function_invalidate(c, images[1].pc+1, 1);
    assert(linked_resume(c, pc, &s, &flags) < 0);
    assert(!linked_run(c, images, 4, pc, &s, &flags));
    assert(cache_stats(c).translations == before.translations+3);

    // Evict and restore an entry, then fault after a successful CALL.
    images[1].pc++;
    s = initial;
    assert(linked_run(c, images, 4, pc, &s, &flags) < 0);
    assert(cache_stats(c).evictions > before.evictions);
    images[1] = (Image){initial.gpr[8], 4, {0x48,0x8b,0x03,0xc3}}; // [RBX] outside RAM
    assert(linked_run(c, images, 4, pc, &s, &flags) == 1);
    assert(!memcmp(&s, &initial, sizeof s) && flags == 0xad7);

    // Jump between two entries without growing the stack. The shared
    // budget must expire even though each individual edge is external.
    images[0] = (Image){pc, 3, {0x41,0xff,0xe0}};
    images[1] = (Image){initial.gpr[8], 3, {0x41,0xff,0xe1}};
    s.gpr[9] = pc;
    initial = s;
    assert(linked_run(c, images, 2, pc, &s, &flags) < 0);
    assert(!memcmp(&s, &initial, sizeof s) && flags == 0xad7);
    images[1].pc = pc+1;
    assert(linked_run(c, images, 2, pc, &s, &flags) < 0);
    assert(linked_run(c, images, 5, pc, &s, &flags) < 0);
}

// Identical guest PCs and bytes. Include cache validation and state copies,
// but exclude the first translation, serial transport and QEMU.
static void measure_linked(Cache *c) {
    enum { TRIALS = 31, REPEATS = 10000 };
    const uint8_t code[] = {0xe8,5,0,0,0, 0x48,0x83,0xc0,7, 0xc3,
                            0x48,0x8d,0x47,17, 0x48,0x0f,0xc8, 0xc3};
    Image images[] = {{0x9000, 10, {0}}, {0x900a, 8, {0}}};
    memcpy(images[0].code, code, 10);
    memcpy(images[1].code, code+10, 8);
    uint64_t samples[3][TRIALS];
    for (int trial = 0; trial < TRIALS; trial++) {
        State state[3] = {seed, seed, seed};
        uint64_t flags[3] = {2, 2, 2};
        for (int k = 0; k < 3; k++) {
            int split = (k + trial) % 3;
            State *s = &state[split];
            uint64_t *f = &flags[split];
            if (split)
                assert(!linked_run(c, images, 2, 0x9000, s, f));
            else
                assert(!stack_run_at(c, 0x9000, code, sizeof code, s, f));
            Stats before = cache_stats(c);
            uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
            for (int i = 0; i < REPEATS; i++) {
                s->gpr[7] = s->gpr[0];
                if (split == 2)
                    assert(!linked_resume(c, 0x9000, s, f));
                else if (split)
                    assert(!linked_run(c, images, 2, 0x9000, s, f));
                else
                    assert(!stack_run_at(c, 0x9000, code, sizeof code, s, f));
            }
            samples[split][trial] = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
            assert(cache_stats(c).translations == before.translations);
            assert(cache_stats(c).links == before.links);
        }
        for (int i = 1; i < 3; i++)
            assert(flags[0] == flags[i] && !memcmp(state, state+i, sizeof(State)));
    }
    for (int i = 0; i < 3; i++)
        qsort(samples[i], TRIALS, sizeof(uint64_t), compare);
    printf("Warm CALL: single %.1f ns, split %.1f ns, resident %.1f ns per dispatch\n",
           (double)samples[0][TRIALS/2] / REPEATS, (double)samples[1][TRIALS/2] / REPEATS,
           (double)samples[2][TRIALS/2] / REPEATS);
}

// The first branch in the callee consumes carry from the preceding
// invocation. Compare with fully materialized x86 flags after each call.
static void batch_equivalence(Cache *c) {
    uint64_t pc = UINT64_C(0xffffffff00009000);
    Image images[] = {
        {pc, 6, {0x50,0x41,0xff,0xd0,0x59,0xc3}},
        {pc+256, 12, {0x72,5, 0x48,0x83,0xc0,7,0xc3, 0x48,0x83,0xc0,1,0xc3}},
    };
    State initial = seed;
    initial.gpr[8] = pc+256;
    unsigned done;
    uint64_t flags = 2;
    assert(linked_batch(c, images, 2, pc, 0, &done, &initial, &flags) < 0 && !done);
    assert(linked_batch(c, images, 2, pc, MAX_BATCH+1, &done, &initial, &flags) < 0 && !done);
    for (unsigned n = 1; n <= MAX_BATCH; n++) {
        for (unsigned bits = 0; bits < 256; bits++) {
            State single = initial;
            single.gpr[0] = (bits & 2 ? INT64_MAX : UINT64_MAX) - (bits >> 2);
            State batch = single;
            uint64_t a = 0x202 | (bits & 0xd5), b = a;
            assert(!linked_batch(c, images, 2, pc, n, &done, &batch, &b));
            assert(done == n);
            for (unsigned j = 0; j < n; j++)
                assert(!linked_resume(c, pc, &single, &a));
            assert(a == b && !memcmp(&single, &batch, sizeof batch));
        }
    }
    // After invalidation a stale entry cannot run even once.
    function_invalidate(c, pc+256, 1);
    State saved = initial;
    assert(linked_batch(c, NULL, 0, pc, MAX_BATCH, &done, &initial, &flags) < 0);
    assert(!done && flags == 2 && !memcmp(&saved, &initial, sizeof saved));

    // Same work at every width, excluding initial translation and I/O.
    enum { TRIALS = 21, CALLS = 16384 };
    const unsigned widths[] = {1, 4, 16, 64};
    uint64_t times[4][TRIALS];
    assert(!linked_batch(c, images, 2, pc, 1, &done, &initial, &flags));
    Stats before = cache_stats(c);
    for (int t = 0; t < TRIALS; t++) {
        for (int k = 0; k < 4; k++) {
            int j = (k+t) % 4;
            unsigned width = widths[j];
            State s = initial;
            uint64_t f = flags;
            uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
            for (unsigned i = 0; i < CALLS; i += width)
                assert(!linked_batch(c, NULL, 0, pc, width, &done, &s, &f) && done == width);
            times[j][t] = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
            assert(s.gpr[0] == initial.gpr[0]+7*CALLS);
        }
    }
    assert(before.links == cache_stats(c).links && before.translations == cache_stats(c).translations);
    printf("Warm linked batch ns/call");
    for (int j = 0; j < 4; j++) {
        qsort(times[j], TRIALS, sizeof(uint64_t), compare);
        printf("  x%u %.2f", widths[j], (double)times[j][TRIALS/2]/CALLS);
    }
    puts("");
}

typedef struct {
    Cache *cache;
    unsigned interval, polls, stop;
    uint64_t invalidate;
} PollTest;

static int poll_test(void *opaque, unsigned done) {
    PollTest *p = opaque;
    assert(done == p->interval * p->polls);
    p->polls++;
    if (done < p->stop)
        return 0;
    if (!p->invalidate)
        return 1;
    function_invalidate(p->cache, p->invalidate, 1);
    return 0;
}

static void slice_boundaries(Cache *c) {
    uint64_t pc = UINT64_C(0xffffffff00009000);
    Image images[] = {
        {pc, 4, {0x41,0xff,0xd0,0xc3}},
        {pc+256, 5, {0x48,0x83,0xc0,7,0xc3}},
    };
    State initial = seed;
    initial.gpr[8] = pc+256;
    initial.gpr[0] = UINT64_MAX-450;
    uint64_t flags = 0xad7;
    unsigned done;
    for (unsigned q = 1; q <= MAX_BATCH; q++) {
        State full = initial;
        uint64_t f = flags;
        assert(!linked_slice(c, images, 2, pc, 193, q, NULL, NULL, &done, &full, &f));
        assert(done == 193 && full.gpr[0] == initial.gpr[0]+7*193);
        for (unsigned stop = 0; stop < 193; stop += q) {
            State s = initial;
            uint64_t sf = flags;
            PollTest event = {c, q, 0, stop, 0};
            assert(!linked_slice(c, images, 2, pc, 193, q, poll_test, &event, &done, &s, &sf));
            assert(done == stop && s.gpr[0] == initial.gpr[0]+7*stop);
            unsigned left = 193-done;
            assert(!linked_slice(c, NULL, 0, pc, left, q, NULL, NULL, &done, &s, &sf));
            assert(done == left && sf == f && !memcmp(&s, &full, sizeof s));
        }
    }
    for (unsigned stop = 0; stop <= 128; stop += 64) {
        State s = initial;
        uint64_t sf = flags;
        PollTest event = {c, 64, 0, stop, pc+258};
        assert(linked_slice(c, images, 2, pc, 193, 64, poll_test, &event, &done, &s, &sf) < 0);
        assert(done == stop && s.gpr[0] == initial.gpr[0]+7*stop);
        assert(linked_resume(c, pc, &s, &sf) < 0);
        images[1].code[3] = 9;
        assert(!linked_slice(c, images, 2, pc, 193-stop, 64, NULL, NULL, &done, &s, &sf));
        assert(done == 193-stop && s.gpr[0] == initial.gpr[0]+7*stop+9*(193-stop));
        images[1].code[3] = 7;
    }

    // Mutate stack and flags before a failed load. Check rollback against
    // one-call execution at every boundary across two full quanta.
    Image load = {pc, 14, {0x50,0x48,0x83,0xc0,7,0x4c,0x8b,3,0x48,0x8d,0x5b,1,0x59,0xc3}};
    for (unsigned stop = 0; stop <= 129; stop++) {
        State s = initial;
        s.gpr[3] = 0x60f9-stop;
        State expected = s;
        uint64_t sf = flags, ef = flags;
        assert(linked_slice(c, &load, 1, pc, 130, 64, NULL, NULL, &done, &s, &sf) == 6);
        assert(done == stop);
        for (unsigned j = 0; j < stop; j++)
            assert(!linked_resume(c, pc, &expected, &ef));
        assert(sf == ef && !memcmp(&s, &expected, sizeof s));
    }
    State saved = initial;
    assert(!linked_slice(c, NULL, 0, pc, 0, 1, NULL, NULL, &done, &initial, &flags));
    assert(!done);
    assert(linked_slice(c, NULL, 0, pc, 1, 0, NULL, NULL, &done, &initial, &flags) < 0);
    assert(linked_slice(c, NULL, 0, pc, 1, 65, NULL, NULL, &done, &initial, &flags) < 0);
    assert(!done && flags == 0xad7 && !memcmp(&initial, &saved, sizeof initial));
}

typedef struct {
    Cache *cache;
    uint64_t base;
    unsigned stop;
    int invalidate;
} ChainEvent;

static int choose_entry(void *context, unsigned done, const State *s,
                        uint64_t flags, uint64_t *pc) {
    ChainEvent *event = context;
    *pc = event->base + 64 * ((s->gpr[0] ^ flags) & 1);
    if (done == event->stop) {
        if (!event->invalidate)
            return 1;
        function_invalidate(event->cache, *pc + 3, 1);
    }
    return 0;
}

static void chain_boundaries(Cache *c) {
    uint64_t base = UINT64_C(0xffffffff00009000);
    Image images[] = {
        {base, 5, {0x48,0x83,0xc0,7,0xc3}},
        {base+64, 5, {0x48,0x83,0xc0,9,0xc3}},
    };
    State frames[MAX_BATCH+1];
    uint64_t flags[MAX_BATCH+1];
    frames[0] = seed;
    frames[0].gpr[0] = UINT64_MAX-90;
    flags[0] = 0xad7;
    for (unsigned i = 0; i < MAX_BATCH; i++) {
        frames[i+1] = frames[i];
        flags[i+1] = flags[i];
        unsigned slot = (frames[i].gpr[0] + flags[i]) % 2;
        assert(!linked_run(c, images, 2, images[slot].pc, &frames[i+1], &flags[i+1]));
        assert(frames[i+1].gpr[0] == frames[i].gpr[0] + 7 + 2*slot);
    }
    for (unsigned stop = 0; stop < MAX_BATCH; stop++) {
        for (int invalidate = 0; invalidate <= 1; invalidate++) {
            ChainEvent event = {c, base, stop, invalidate};
            State s = frames[0];
            uint64_t f = flags[0];
            unsigned done;
            int status = linked_chain(c, images, 2, base, MAX_BATCH, choose_entry,
                                      &event, &done, &s, &f);
            assert(status == -invalidate && done == stop && f == flags[stop]);
            assert(!memcmp(&s, &frames[stop], sizeof s));
            if (invalidate)
                assert(linked_resume(c, base, &s, &f) < 0);
            event.stop = MAX_BATCH;
            assert(!linked_chain(c, images, invalidate ? 2 : 0, base, MAX_BATCH-stop,
                                 choose_entry, &event, &done, &s, &f));
            assert(done == MAX_BATCH-stop && f == flags[MAX_BATCH]);
            assert(!memcmp(&s, &frames[MAX_BATCH], sizeof s));
        }
    }
}

int main(void) {
    function_addresses();
    puts("PASS: 64-bit guest PCs, function LRU and selective invalidation");
    Cache *c = cache_create();
    assert(c);
    changes(c);
    diamond(c);
    leaf_returns(c);
    ordinary_arguments(c);
    puts("PASS: 49 signed products, bounds and counter changes");
    pressure(c);
    puts("PASS: cache hits, code changes, relinking, range invalidation, faults and eviction");
    optimized_functions(c);
    puts("PASS: optimized functions, branches, fuel, vector bounds, literals and flags");
    stack_calls(c);
    stack_locals(c);
    puts("PASS: local calls, high return PCs, stack guards, rollback and fuel");
    direct_exit(c);
    linked_calls(c);
    puts("PASS: linked entries, cache replacement, visibility, faults and shared fuel");
    indirect_calls(c);
    puts("PASS: indirect calls, target validation, rollback and tail-loop budget");
    measure(c);
    measure_linked(c);
    chain_boundaries(c);
    puts("PASS: result and carry dispatch, yield and invalidation at all 64 boundaries");
    slice_boundaries(c);
    puts("PASS: slice yields, invalidation, replacement and 130 fault boundaries");
    batch_equivalence(c);
    puts("PASS: 16384 batch comparisons with carry-dependent nested calls");
    cache_destroy(c);
}
