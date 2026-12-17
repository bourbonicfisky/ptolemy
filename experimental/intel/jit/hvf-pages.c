// Isolated Apple Silicon experiment. No Snow RAM or live QEMU page tables.
#include <Hypervisor/Hypervisor.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d failed: %s\n", __LINE__, #x); exit(1); } } while (0)
#define HV(x) CHECK((x) == HV_SUCCESS)
enum { TEXT = 0x400000, TABLES = 0x404000, RAM = 0x408000, VA = 0x600000, SIZE = 0x4000 };
static hv_vcpu_t cpu;
static hv_vcpu_exit_t *event;

static void *region(uint64_t ipa, hv_memory_flags_t flags)
{
    void *p;
    CHECK(!posix_memalign(&p, SIZE, SIZE));
    memset(p, 0, SIZE);
    HV(hv_vm_map(p, ipa, SIZE, flags));
    return p;
}

// Only plain present user PTEs, within our synthetic RAM. The EL1 translated
// load/store must obey the guest's user write permission. Never executable.
static uint64_t leaf(uint64_t pte)
{
    uint64_t pa = pte & ~0xfffull;
    if ((pte & 0xffd) != 5 || pa < RAM || pa >= RAM + SIZE)
        return 0;
    return pa | (3ull << 53) | 0x703 | ((pte & 2) ? 0 : 0x80);
}

static uint64_t sysreg(hv_sys_reg_t r)
{
    uint64_t x;
    HV(hv_vcpu_get_sys_reg(cpu, r, &x));
    return x;
}

static uint64_t run_exception(void)
{
    for (int i = 0; i < 10; i++) {
        HV(hv_vcpu_run(cpu));
        if (event->reason != HV_EXIT_REASON_CANCELED)
            break;
    }
    CHECK(event->reason == HV_EXIT_REASON_EXCEPTION);
    return event->exception.syndrome;
}

static unsigned next_break(void)
{
    uint64_t syn = run_exception();
    CHECK((syn >> 26) == 0x3c);
    return syn & 0xffff;
}

static void run_until_break(unsigned expected)
{
    CHECK(next_break() == expected);
}

#ifdef PT_HVF_TEST
#include "hvf-watch.h"
static HVFWatch watch;
enum { ENTRY = TEXT + 256, GUEST = RAM + SIZE, PAGE = 4096, X86_BASE = 0x6000 };
static HVFLink copy_loop = { .entry = ENTRY, .rip = 0x9000 }, pairs[16];
static HVFLink *active = &copy_loop;
static X86Memory guest;
static uint64_t *pte;

static uint64_t *make_root(unsigned root)
{
    for (unsigned offset = root; offset < root + 3 * PAGE; offset += PAGE)
        *(uint64_t *)(guest.ram + offset) = (offset + PAGE) | 7;
    uint64_t *leaves = (uint64_t *)(guest.ram + root + 3 * PAGE);
    leaves[9] = (3 * PAGE) | 5;
    return leaves;
}

// Map all RAM once at stage 2. Only explicit shadow mappings can
// reach the two sets of x86 page tables or the spare code pages.
_Static_assert(SIZE == HVF_GRANULE, "stage-2 granule");
static const uint8_t *map_program(const uint8_t *program, size_t length)
{
    void *storage;
    CHECK(!posix_memalign(&storage, SIZE, 4 * SIZE));
    memset(storage, 0, 4 * SIZE);
    guest = (X86Memory){ storage, 4 * SIZE, SIZE };
    HV(hv_vm_map(storage, GUEST, guest.size, HV_MEMORY_READ | HV_MEMORY_WRITE));
    pte = make_root(SIZE);
    pte[6] = 7;
    pte[7] = PAGE | 7;
    CHECK(length <= PAGE);
    memcpy(guest.ram + 3 * PAGE, program, length);
    X86Walk fetch = x86_walk(&guest, 0x9000, X86_FETCH, true);
    CHECK(fetch.status == X86_MAPPED && !fetch.writable && !fetch.dirty);
    return guest.ram + fetch.physical;
}

// An ordinary fault entry does not necessarily have recoverable guest
// flags or an instruction the interpreter can decode.
static void check_exit_sites(void)
{
    const uint8_t loop[] = {
        0x48,0x8b,0x06,             // mov rax,[rsi]
        0x89,0x47,0x04,             // mov [rdi+4],eax (displacement)
        0x48,0x01,0xd6,             // add rsi,rdx
        0x89,0x07,                  // mov [rdi],eax (new flags)
        0x48,0x83,0xe9,1,0x75,0xef // sub rcx,1 / jnz start
    };
    uint32_t output[MAX_WORDS];
    HVFFault sites[MAX_WORDS];
    size_t n = translate_hvf(loop, sizeof(loop), output, sites);
    unsigned hits = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!sites[i].offset_plus_one)
            continue;
        CHECK(hits < 3);
        CHECK(sites[i].offset_plus_one == ((unsigned[]){1, 4, 10})[hits]);
        CHECK(sites[i].mov_length == (hits ? 0 : 3));
        ++hits;
    }
    CHECK(hits == 3);
}

static void emit_copy(uint32_t *text)
{
    // mov eax,[rsi]; mov [rdi],eax; add rsi,rdx; add rdi,rdx; sub rcx,1; jnz start
    const uint8_t copy[] = {0x8b,0x06, 0x89,0x07, 0x48,0x01,0xd6, 0x48,0x01,0xd7,
                            0x48,0x83,0xe9,0x01, 0x75,0xf0};
    uint32_t output[MAX_WORDS];
    copy_loop.words = translate_hvf(map_program(copy, sizeof(copy)), sizeof(copy), output, copy_loop.sites);
    CHECK(copy_loop.words && copy_loop.words * 4 <= 1024 - (ENTRY - TEXT));
    memcpy(text + (ENTRY - TEXT) / 4, output, copy_loop.words * 4);
    text[4 + 32] = 0xd4200000; // standalone invalidate stub at TEXT+128
    memcpy(text + 32, text, 16);
}

static void emit_pairs(uint32_t *text)
{
    // Each pair gets a 256-byte slot in the second ARM code page.
    for (unsigned cc = 0; cc < 16; ++cc) {
        uint8_t program[] = {
            (cc & 2) ? 0x48 : 0x40, (cc & 1) ? 0x29 : 0x01, 0xd3, // ADD/SUB (R)BX,(R)DX
            0x8b,0x16,                 // MOV EDX,[RSI] overwrites one arithmetic input
            0x89,0x1f,                 // MOV [RDI],EBX
            0x70 + cc,0x03,            // Jcc over ADD
            0x4d,0x01,0xc8,            // ADD R8,R9
            0x48,0x83,0xe9,1,0x75,0xf1 // SUB RCX,1 / JNZ to MOV
        };
        HVFLink *p = &pairs[cc];
        p->rip = 0x9040 + cc * 32;
        p->entry = TEXT + PAGE + cc * 256;
        X86Walk fetch = x86_walk(&guest, p->rip, X86_FETCH, true);
        CHECK(fetch.status == X86_MAPPED && !fetch.writable);
        uint8_t *src = guest.ram + fetch.physical;
        memcpy(src, program, sizeof(program));
        p->code = text + (p->entry - TEXT) / 4;
        p->capacity = 256 / sizeof(*text);
        p->length = sizeof(program);
        p->split = 3;
        CHECK(hvf_link_prepare(p, &guest).status == STEP_OK);

        // Reject an interior split, a predecessor with no flag producer
        // and a bad back edge. Never publish a partial link on failure.
        if (!cc) {
            uint32_t output[MAX_WORDS];
            HVFFault scratch[MAX_WORDS];
            CHECK(!translate_hvf_pair(program, sizeof(program), 2, output, scratch));
            program[1] = 0x89;
            CHECK(!translate_hvf_pair(program, sizeof(program), 3, output, scratch));
            program[1] = 0x01;
            program[sizeof(program)-1]++;
            CHECK(!translate_hvf_pair(program, sizeof(program), 3, output, scratch));
        }
    }
}

enum { SPILL = TEXT + 1024, REPEAT = TEXT + 1536, BENCH_CC = 2 };

static void emit_comparison(uint32_t *text)
{
    // Duplicate one pair with just the register transfer changed. Store
    // the four pairs at the boundary and enter through the four LDPs.
    const HVFLink *p = &pairs[BENCH_CC];
    const uint32_t *src = text + (p->entry - TEXT) / 4;
    uint32_t *dst = text + (SPILL - TEXT) / 4;
    size_t edge = 0;
    while (edge < p->words && src[edge] != (0x14000000 | (ENTRY_LOADS + 1)))
        ++edge;
    CHECK(edge + ENTRY_LOADS < p->words && (p->words + 4) * 4 <= REPEAT - SPILL);
    CHECK(!memcmp(src, src + edge + 1, ENTRY_LOADS * 4));
    memcpy(dst, src, edge * 4);
    const uint32_t spill[] = {0xa9000801, 0xa9011003, 0xa9032007, 0xa9042809, 0x14000001};
    memcpy(dst + edge, spill, sizeof(spill));
    memcpy(dst + edge + 5, src + edge + 1, (p->words - edge - 1) * 4);

    // One host entry per sample. X19 = state, X20 = function, X21 =
    // iterations, X22 = 1. Re-arm RCX and stop early on an error.
    const uint32_t repeat[] = {
        0xaa1303e0, 0xf9000416, 0xd63f0280, // MOV X0,X19 / STR X22,[X0,#8] / BLR X20
        0x35000060, 0xf10006b5, 0x54ffff61, // CBNZ W0,done / SUBS X21,X21,1 / B.NE loop
        0xd4200000
    };
    memcpy(text + (REPEAT - TEXT) / 4, repeat, sizeof(repeat));
}

static uint64_t reg(hv_reg_t r)
{
    uint64_t v;
    HV(hv_vcpu_get_reg(cpu, r, &v));
    return v;
}

static void invalidate(void)
{
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, TEXT + 128));
    HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, 0x3c5));
    run_until_break(0);
}

static void check_abort(unsigned x86_offset, unsigned syndrome, uint64_t address)
{
    uint64_t pc = sysreg(HV_SYS_REG_ELR_EL1);
    uint64_t esr = sysreg(HV_SYS_REG_ESR_EL1);
    CHECK(pc >= active->entry && pc < active->entry + active->words * 4 && !(pc & 3));
    CHECK(active->sites[(pc - active->entry) / 4].offset_plus_one == x86_offset + 1);
    CHECK((esr >> 26) == 0x25 && (esr & 0x7f) == syndrome);
    CHECK(sysreg(HV_SYS_REG_FAR_EL1) == address);
}

static void translated_copy(uint64_t *data, uint32_t *ram)
{
    State *state = (State *)(ram + 3072);
    data[4] = leaf((RAM + 12288) | 7);
    // Preserve page one as destination. Page two initially faults.
    HV(hv_vcpu_set_sys_reg(cpu, HV_SYS_REG_SCTLR_EL1, sysreg(HV_SYS_REG_SCTLR_EL1) | 2));
    invalidate();
    state->gpr[1] = 1024;
    state->gpr[2] = 4;
    state->gpr[6] = 0x6000;
    state->gpr[7] = 0x7800;
    for (unsigned i = 0; i < 1024; i++)
        ram[i] = 0x5aa50000u + i;
    HV(hv_vcpu_set_reg(cpu, HV_REG_X0, VA + 16384));
    HV(hv_vcpu_set_reg(cpu, HV_REG_LR, TEXT + 20));
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, active->entry));
    run_until_break(20);
    uint64_t pc = sysreg(HV_SYS_REG_ELR_EL1), flags = sysreg(HV_SYS_REG_SPSR_EL1);
    check_abort(2, 0x47, VA + 8192);
    CHECK(reg(HV_REG_X2) == 512 && reg(HV_REG_X7) == 0x6800 && reg(HV_REG_X8) == 0x8000);
    CHECK(!memcmp(ram, ram + 1536, 2048) && ram[2048] == 0);
    // Change a committed word and the input to the interrupted store.
    // Neither the first half nor the faulting element's load may replay.
    ram[1536] = 7;
    uint32_t held = ram[512];
    ram[512] = 11;
    data[2] = leaf((RAM + 8192) | 7);
    invalidate();
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, pc));
    HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, flags));
    run_until_break(0);
    CHECK(reg(HV_REG_X0) == 0 && state->gpr[1] == 0);
    CHECK(state->gpr[6] == 0x7000 && state->gpr[7] == 0x8800);
    CHECK(ram[1536] == 7 && ram[2048] == held);
    CHECK(!memcmp(ram + 513, ram + 2049, 511 * 4));
    CHECK(!ram[1535] && !ram[2560]);
    // An out-of-window x86 store must never reach the state page.
    state->gpr[1] = 1;
    state->gpr[6] = 0x6000;
    state->gpr[7] = 0xa000;
    uint64_t original = state->gpr[0];
    HV(hv_vcpu_set_reg(cpu, HV_REG_X0, VA + 16384));
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, active->entry));
    run_until_break(0);
    CHECK(reg(HV_REG_X0) == 3 && state->gpr[0] == original);

    // A split word must fault before writing either page. The paged
    // fixture below exercises the interpreter at this boundary.
    uint32_t before = ram[2047];
    state->gpr[7] = 0x7ffe;
    HV(hv_vcpu_set_reg(cpu, HV_REG_X0, VA + 16384));
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, active->entry));
    run_until_break(20);
    check_abort(2, 0x61, VA + 8190);
    CHECK(ram[2047] == before && ram[2048] == held);

    // Revoke page two and confirm a load is attributed to byte zero.
    data[2] = 0;
    invalidate();
    state->gpr[6] = 0x8000;
    state->gpr[7] = 0x7000;
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, active->entry));
    run_until_break(20);
    check_abort(0, 7, VA + 8192);
    CHECK(reg(HV_REG_X2) == 1 && ram[1024] == 123);
    puts("PASS translated x86 copy: 512 committed, fault at store +2, resume 512, state guard, split word and revoked load");
}

static void replace_mapping(uint64_t *slot, uint64_t mapping)
{
    if (*slot) {
        *slot = 0;
        invalidate();
    }
    *slot = mapping;
    invalidate();
}

typedef struct {
    X86Frame frame;
    HVFLink *link;
    uint64_t generation, arm_pc, pstate;
    unsigned length;
} MoveExit;

// GPRs outside this set still have their entry values in the state page.
static const unsigned live[] = {0, 1, 2, 3, 6, 7, 8, 9};

static MoveExit capture_move_at(const State *entry, uint64_t flags, uint64_t pc, uint64_t pstate)
{
    CHECK(pc >= active->entry && pc < active->entry + active->words * 4 && !(pc & 3));
    HVFFault site = active->sites[(pc - active->entry) / 4];
    CHECK(site.offset_plus_one && site.mov_length);
    MoveExit exit_state = { .link = active, .generation = active->generation,
                            .arm_pc = pc, .pstate = pstate,
                            .length = site.mov_length };
    X86Frame *s = &exit_state.frame;
    memcpy(s->gpr, entry->gpr, sizeof(s->gpr));
    for (unsigned i = 0; i < sizeof(live)/sizeof(*live); ++i)
        s->gpr[live[i]] = reg(HV_REG_X1 + live[i]);
    CHECK(s->gpr[1] && s->gpr[1] <= entry->gpr[1]);
    s->rip = active->rip + site.offset_plus_one - 1;
    // A taken loop back edge supersedes the incoming arithmetic flags.
    if (s->gpr[1] != entry->gpr[1]) {
        s->rflags = x86_count_flags(flags, s->gpr[1]);
    } else if (site.linked_flags) {
        // The predecessor normalized ARM C to !CF. Its low result byte
        // and operand XOR survive even if a MOV overwrote an input.
        uint64_t nzcv = reg(HV_REG_X17);
        uint8_t result = reg(HV_REG_X11);
        s->rflags = (flags & ~UINT64_C(0x8d5)) |
                    ((nzcv >> 31 & 1) << 7) | ((nzcv >> 30 & 1) << 6) |
                    ((nzcv >> 28 & 1) << 11) | (!(nzcv >> 29 & 1)) |
                    ((reg(HV_REG_X16) ^ result) & 16) |
                    (__builtin_parity(result) ? 0 : 4);
    } else {
        s->rflags = flags;
    }
    return exit_state;
}

static MoveExit capture_move(const State *entry, uint64_t flags)
{
    return capture_move_at(entry, flags, sysreg(HV_SYS_REG_ELR_EL1), sysreg(HV_SYS_REG_SPSR_EL1));
}

static bool current_exit(const MoveExit *saved)
{
    return saved->link == active && (active == &copy_loop ||
           hvf_link_current(active, &guest, saved->generation));
}

static void restore_move(const MoveExit *saved)
{
    for (unsigned i = 0; i < sizeof(live)/sizeof(*live); ++i)
        HV(hv_vcpu_set_reg(cpu, HV_REG_X1 + live[i], saved->frame.gpr[live[i]]));
    HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, saved->pstate));
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, saved->arm_pc + 4));
}

// Never step changed source bytes or return into replaced ARM code.
// A store through an alias can change the pair during the step itself.
static X86Step resume_move(MoveExit *saved)
{
    CHECK(saved->length && !watch.count);
    if (!current_exit(saved))
        return (X86Step){ .status = STEP_REDISPATCH, .address = saved->frame.rip };
    uint64_t next = saved->frame.rip + saved->length;
    X86Step step = x86_step(&guest, &saved->frame);
    if (step.status != STEP_OK)
        return step;
    CHECK(saved->frame.rip == next);
    saved->length = 0;
    if (!current_exit(saved))
        return (X86Step){ .status = STEP_REDISPATCH, .address = next };
    restore_move(saved);
    return step;
}

// Alignment faults may use the interpreter. Ordinary translation and
// permission faults continue to use the demand-mapped hardware path.
typedef struct {
    State *entry;
    uint64_t flags;
    unsigned remaining;
} MoveBudget;

static unsigned run_copy(uint64_t *data, unsigned expected_fills, MoveBudget *moves)
{
    unsigned fills = 0;
    for (;;) {
        unsigned stop = next_break();
        if (!stop) {
            CHECK(reg(HV_REG_X0) == 0 && fills == expected_fills);
            return 0;
        }
        CHECK(stop == 20);
        uint64_t pc = sysreg(HV_SYS_REG_ELR_EL1);
        uint64_t flags = sysreg(HV_SYS_REG_SPSR_EL1);
        uint64_t esr = sysreg(HV_SYS_REG_ESR_EL1);
        uint64_t far = sysreg(HV_SYS_REG_FAR_EL1);
        bool write = esr & 64;
        CHECK(far >= VA && far <= VA + 3 * PAGE - 4);
        check_abort(write ? 2 : 0, esr & 127, far);
        if ((esr & 63) == 0x21) {
            CHECK(moves && moves->remaining);
            MoveExit saved = capture_move(moves->entry, moves->flags);
            CHECK(saved.frame.gpr[write ? 7 : 6] == X86_BASE + far - VA);
            X86Step step = resume_move(&saved);
            if (step.status == STEP_PAGE_FAULT) {
                CHECK(fills == expected_fills);
                HV(hv_vcpu_set_reg(cpu, HV_REG_PC, pc));
                HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, flags));
                return step.error;
            }
            CHECK(step.status == STEP_OK);
            --moves->remaining;
            continue;
        }
        CHECK((esr & 63) == 7 || (esr & 63) == 15);
        X86Walk walk = x86_walk(&guest, X86_BASE + far - VA, write ? X86_WRITE : X86_READ, true);
        if (walk.status == X86_PAGE_FAULT) {
            CHECK(fills == expected_fills);
            // No guest exception delivery yet. Leave the vCPU positioned
            // at the interrupted access for the test's page repair.
            HV(hv_vcpu_set_reg(cpu, HV_REG_PC, pc));
            HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, flags));
            return walk.error;
        }
        CHECK(walk.status == X86_MAPPED && walk.physical < 3 * PAGE);
        CHECK(++fills <= expected_fills);
        uint64_t pa = GUEST + (walk.physical & ~0xfffull);
        // Keep clean pages read-only until the first guest store sets D.
        uint64_t mapping = pa | (3ull << 53) | 0x703 |
                           ((walk.writable && walk.dirty) ? 0 : 0x80);
        replace_mapping(&data[(far - VA) / PAGE], mapping);
        HV(hv_vcpu_set_reg(cpu, HV_REG_PC, pc));
        HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, flags));
    }
}

static unsigned demand_copy(uint64_t *data, unsigned expected_fills)
{
    return run_copy(data, expected_fills, NULL);
}

static void start_copy(State *s, unsigned count, unsigned src, unsigned dst)
{
    if (watch.count)
        CHECK(hvf_watch_current(&watch, active, &guest));
    else if (active != &copy_loop)
        CHECK(hvf_link_prepare(active, &guest).status == STEP_OK);
    s->gpr[1] = count;
    s->gpr[2] = 4;
    s->gpr[6] = src;
    s->gpr[7] = dst;
    HV(hv_vcpu_set_reg(cpu, HV_REG_X0, VA + 4 * PAGE));
    HV(hv_vcpu_set_reg(cpu, HV_REG_LR, TEXT + 20));
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, active->entry));
    HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, 0x3c5));
}

// Switch only at block boundaries. The standalone copy loop remains
// pinned. Linked programs revalidate their own pages on dispatch.
static void switch_root(uint64_t *data, uint64_t root)
{
    CHECK(!watch.count);
    memset(data, 0, 3 * sizeof(*data));
    invalidate();
    guest.cr3 = root;
    X86Walk fetch = x86_walk(&guest, 0x9000, X86_FETCH, true);
    CHECK(fetch.status == X86_MAPPED && fetch.physical == 3 * PAGE && !fetch.writable);
}

static void paged_copy(uint64_t *data, State *state)
{
    switch_root(data, SIZE);
    uint32_t *ram = (uint32_t *)guest.ram;
    for (unsigned i = 0; i < 1024; ++i)
        ram[i] = 0x12340000 + i;
    start_copy(state, 1024, 0x6000, 0x7800);
    CHECK(demand_copy(data, 2) == 6); // missing user store
    CHECK(reg(HV_REG_X2) == 512 && reg(HV_REG_X8) == 0x8000);
    CHECK(!memcmp(ram, ram + 1536, 2048) && !ram[2048]);
    CHECK((pte[6] & 0x60) == 0x20 && (pte[7] & 0x60) == 0x60);
    uint32_t held = ram[512];
    ram[512] = 7;
    ram[1536] = 11;
    pte[8] = (2 * PAGE) | 5;
    CHECK(demand_copy(data, 0) == 7); // present, user read-only
    CHECK(!ram[2048] && !(pte[8] & 0x40));
    pte[8] |= 2;
    CHECK(!demand_copy(data, 1));
    CHECK(ram[1536] == 11 && ram[2048] == held && (pte[8] & 0x40));
    CHECK(!memcmp(ram + 513, ram + 2049, 511 * 4));
    CHECK(!state->gpr[1] && state->gpr[6] == 0x7000 && state->gpr[7] == 0x8800);

    start_copy(state, 1024, 0x6000, 0x7800);
    CHECK(!demand_copy(data, 0)); // all 2,048 accesses hit in hardware
    CHECK(!memcmp(ram, ram + 1536, PAGE));
    // First write to a clean source page must update its x86 dirty bit.
    start_copy(state, 1, 0x7804, 0x6000);
    CHECK(!demand_copy(data, 1));
    CHECK(ram[0] == ram[1] && (pte[6] & 0x40));
    puts("PASS x86 demand paging: #PF 6/7 at store +2, precise resume, 2048 warm accesses without refill, dirty promotion");

    // The old root has a writable page six. Root two changes both
    // its backing and permission. A stale writable hit would corrupt RAM.
    uint64_t *other = make_root(2 * SIZE);
    other[6] = (2 * PAGE) | 5;
    other[7] = PAGE | 7;
    ram[0] = 31;
    ram[1024] = 41;
    ram[2048] = 59;
    switch_root(data, 2 * SIZE);
    start_copy(state, 1, 0x7000, 0x6000);
    CHECK(demand_copy(data, 1) == 7);
    CHECK(ram[0] == 31 && ram[2048] == 59);
    // Discard the failed invocation and read the remapped source.
    start_copy(state, 1, 0x6000, 0x7000);
    CHECK(!demand_copy(data, 2) && ram[1024] == 59);
    switch_root(data, SIZE);
    start_copy(state, 1, 0x6000, 0x7000);
    CHECK(!demand_copy(data, 2) && ram[1024] == 31);
    puts("PASS CR3 switch and return: same linear address, independent backing and write permissions");
}

static void interpreted_copy(uint64_t *data, State *state)
{
    switch_root(data, SIZE);
    start_copy(state, 1, 0x6000, 0x7000);
    CHECK(!demand_copy(data, 2));
    const uint64_t flags = 0xad7;
    state->gpr[5] = 0x12345678; // preserved outside the live set
    start_copy(state, 1, 0x6001, 0x7004);
    run_until_break(20);
    check_abort(0, 0x21, VA + 1);
    MoveExit first = capture_move(state, flags);
    CHECK(first.frame.rip == 0x9000 && first.frame.rflags == flags);
    CHECK(resume_move(&first).status == STEP_OK);
    CHECK(!demand_copy(data, 0));
    CHECK(!memcmp(guest.ram + 1, guest.ram + PAGE + 4, 4));

    // A stride of six makes only the middle iteration unaligned.
    // Compare all three iterations with a separate interpreted run.
    start_copy(state, 3, 0x6000, 0x7ff8);
    state->gpr[2] = 6;
    uint8_t *bytes = malloc(guest.size);
    CHECK(bytes);
    memcpy(bytes, guest.ram, guest.size);
    X86Memory oracle = guest;
    oracle.ram = bytes;
    X86Frame reference = { .rip = 0x9000, .rflags = flags };
    memcpy(reference.gpr, state->gpr, sizeof(reference.gpr));
    pte[8] = 0;
    run_until_break(20);
    check_abort(0, 0x21, VA + 6);
    MoveExit load = capture_move(state, flags);
    for (unsigned i = 0; i < 6; ++i)
        CHECK(x86_step(&oracle, &reference).status == STEP_OK);
    CHECK(reference.rflags == 0x202 && reference.gpr[1] == 2);
    CHECK(!memcmp(&load.frame, &reference, sizeof(reference)));
    CHECK(resume_move(&load).status == STEP_OK);
    run_until_break(20);
    check_abort(2, 0x61, VA + 2 * PAGE - 2);
    MoveExit store = capture_move(state, flags);
    CHECK(x86_step(&oracle, &reference).status == STEP_OK);
    CHECK(!memcmp(&store.frame, &reference, sizeof(reference)));
    uint8_t *dst = guest.ram + 2 * PAGE - 2;
    uint8_t before[4];
    memcpy(before, dst, 4);
    X86Step fault = resume_move(&store);
    CHECK(fault.status == STEP_PAGE_FAULT && fault.error == 6 && fault.address == 0x8000);
    pte[8] = (2 * PAGE) | 5;
    fault = resume_move(&store);
    CHECK(fault.status == STEP_PAGE_FAULT && fault.error == 7 && fault.address == 0x8000);
    CHECK(!memcmp(&store.frame, &reference, sizeof(reference)) && !memcmp(before, dst, 4));
    // A repeated load or an earlier store would now change the result.
    guest.ram[6] ^= 0xff;
    guest.ram[0x1ff8] ^= 0xff;
    bytes[6] ^= 0xff;
    bytes[0x1ff8] ^= 0xff;
    pte[8] |= 2;
    CHECK(resume_move(&store).status == STEP_OK);
    CHECK(!demand_copy(data, 1));
    for (unsigned i = 7; i < 18; ++i)
        CHECK(x86_step(&oracle, &reference).status == STEP_OK);
    CHECK(reference.rip == 0x9010 && reference.rflags == 0x246);
    CHECK(!memcmp(reference.gpr, state->gpr, sizeof(reference.gpr)));
    CHECK(!memcmp(bytes, guest.ram, 3 * PAGE));
    free(bytes);
    puts("PASS native -> interpreter -> native: precise RIP/GPR/RFLAGS, split store #PF 6/7, no replay, reference match");
}

// All three data mappings are warm. Mix aligned hardware operations
// and repeated interpreted accesses on both sides of a page boundary.
static void mixed_copies(uint64_t *data, State *state)
{
    uint8_t *bytes = malloc(guest.size);
    CHECK(bytes);
    X86Memory oracle = guest;
    oracle.ram = bytes;
    unsigned total = 0;
    for (unsigned stride = 4; stride <= 7; ++stride) {
        for (unsigned pair = 0; pair < 16; ++pair) {
            unsigned src = 0x6100 + pair / 4, dst = 0x7ff0 + pair % 4;
            const unsigned count = 9;
            for (unsigned i = 0; i < 64; ++i)
                guest.ram[0x100 + i] = 11 * i + pair * stride;
            memset(guest.ram + 0x1ff0, 0xcd, 64);
            memcpy(bytes, guest.ram, guest.size);
            start_copy(state, count, src, dst);
            state->gpr[2] = stride;
            X86Frame reference = { .rip = 0x9000, .rflags = 0x202 };
            memcpy(reference.gpr, state->gpr, sizeof(reference.gpr));
            MoveBudget moves = { state, reference.rflags, 0 };
            for (unsigned i = 0; i < count; ++i) {
                moves.remaining += !!((src + stride * i) & 3);
                moves.remaining += !!((dst + stride * i) & 3);
                for (unsigned j = 0; j < 6; ++j)
                    CHECK(x86_step(&oracle, &reference).status == STEP_OK);
            }
            total += moves.remaining;
            CHECK(!run_copy(data, 0, &moves) && !moves.remaining);
            CHECK(reference.rip == 0x9010 && reference.rflags == 0x246);
            CHECK(!memcmp(state->gpr, reference.gpr, sizeof(reference.gpr)));
            CHECK(!memcmp(guest.ram, bytes, 3 * PAGE));
        }
    }
    free(bytes);
    CHECK(total == 864);
    printf("PASS 64 mixed native copies: %u interpreted accesses, 288 direct, zero refills\n", total);
}

// Compare the predecessor's live state at each exit and the completed
// path with an independent instruction-by-instruction execution.
static void linked_pairs(State *state)
{
    static const uint64_t values[] = {
        0, 1, 15, 16, 0x7fffffff, 0x80000000, UINT32_MAX,
        INT64_MAX, UINT64_C(1) << 63, UINT64_MAX
    };
    uint8_t *bytes = malloc(guest.size);
    CHECK(bytes);
    X86Memory oracle = guest;
    oracle.ram = bytes;
    unsigned cases = 0, exits = 0;
    for (unsigned cc = 0; cc < 16; ++cc) {
        active = &pairs[cc];
        unsigned paths = 0;
        for (unsigned i = 0; i < sizeof(values)/sizeof(*values); ++i) {
            for (unsigned j = 0; j < sizeof(values)/sizeof(*values); ++j) {
                unsigned count = 1 + ((i + j) & 1);
                unsigned offset = (i + 2 * j) & 3;
                start_copy(state, count, 0x6100 + offset, 0x7100 + offset);
                state->gpr[2] = values[j];
                state->gpr[3] = values[i];
                state->gpr[8] = 0;
                state->gpr[9] = 1;
                memset(guest.ram + 0x1100, 0xa5, 8);
                memcpy(bytes, guest.ram, guest.size);
                uint64_t flags = (i & 1) ? 0xad7 : 0x202;
                X86Frame ref = { .rip = active->rip, .rflags = flags };
                memcpy(ref.gpr, state->gpr, sizeof(ref.gpr));
                CHECK(x86_step(&oracle, &ref).status == STEP_OK);
                for (unsigned iteration = 0; iteration < count; ++iteration) {
                    for (unsigned store = 0; store < 2; ++store) {
                        if (offset) {
                            run_until_break(20);
                            check_abort(3 + 2 * store, store ? 0x61 : 0x21,
                                        VA + (store ? 0x1100 : 0x100) + offset);
                            MoveExit saved = capture_move(state, flags);
                            CHECK(!memcmp(&saved.frame, &ref, sizeof(ref)));
                            CHECK(resume_move(&saved).status == STEP_OK);
                            ++exits;
                        }
                        CHECK(x86_step(&oracle, &ref).status == STEP_OK);
                    }
                    CHECK(x86_step(&oracle, &ref).status == STEP_OK); // Jcc
                    bool fallthrough = ref.rip == active->rip + 9;
                    if (!iteration)
                        paths |= fallthrough ? 1 : 2;
                    if (fallthrough)
                        CHECK(x86_step(&oracle, &ref).status == STEP_OK);
                    CHECK(x86_step(&oracle, &ref).status == STEP_OK); // SUB
                    CHECK(x86_step(&oracle, &ref).status == STEP_OK); // JNZ
                }
                run_until_break(0);
                CHECK(reg(HV_REG_X0) == 0 && ref.rip == active->rip + 18);
                CHECK(!memcmp(state->gpr, ref.gpr, sizeof(ref.gpr)));
                CHECK(!memcmp(guest.ram, bytes, 3 * PAGE));
                ++cases;
            }
        }
        CHECK(paths == 3);
    }
    active = &copy_loop;
    free(bytes);
    printf("PASS %u linked cases: all 16 Jcc both ways, %u recovered frames, resident integer registers\n",
           cases, exits);
}

// A real permission fault after the link, with both inputs to the ADD
// already overwritten. The delayed JB must still see the original carry.
static void linked_protection(uint64_t *data, State *state)
{
    active = &pairs[2]; // ADD RBX,RDX / MOV EDX,[RSI] / MOV [RDI],EBX / JB
    pte[8] = (2 * PAGE) | 5;
    switch_root(data, SIZE);
    X86Walk read = x86_walk(&guest, 0x8000, X86_READ, true);
    CHECK(read.status == X86_MAPPED && !read.writable && read.physical == 2 * PAGE);
    replace_mapping(&data[2], (GUEST + read.physical) | (3ull << 53) | 0x783);
    uint32_t *ram = (uint32_t *)(guest.ram + read.physical);
    ram[0] = 42;
    ram[1] = 99;
    start_copy(state, 1, 0x8000, 0x8004);
    state->gpr[2] = 1;
    state->gpr[3] = UINT64_MAX;
    state->gpr[8] = 0;
    state->gpr[9] = 1;
    run_until_break(20);
    check_abort(5, 0x4f, VA + 2 * PAGE + 4);
    MoveExit store = capture_move(state, 0x202);
    CHECK(store.frame.rip == active->rip + 5 && store.frame.rflags == 0x257);
    CHECK(store.frame.gpr[3] == 0 && store.frame.gpr[2] == 42);
    CHECK(state->gpr[3] == UINT64_MAX && state->gpr[2] == 1);
    X86Step fault = resume_move(&store);
    CHECK(fault.status == STEP_PAGE_FAULT && fault.error == 7 && fault.address == 0x8004);
    CHECK(ram[1] == 99 && !(pte[8] & 0x40));
    ram[0] = 17;
    pte[8] |= 2;
    data[2] = 0;
    invalidate();
    CHECK(resume_move(&store).status == STEP_OK);
    run_until_break(0);
    CHECK(!reg(HV_REG_X0) && !state->gpr[8] && !state->gpr[1]);
    CHECK(state->gpr[2] == 42 && !state->gpr[3] && !ram[1] && (pte[8] & 0x40));
    active = &copy_loop;
    puts("PASS linked write protection: live carry, zero, parity and auxiliary carry survived #PF and retry");
}

static uint64_t median_time(uint64_t *samples, unsigned count)
{
    for (unsigned i = 1; i < count; ++i) {
        uint64_t value = samples[i];
        unsigned j = i;
        while (j && samples[j-1] > value) {
            samples[j] = samples[j-1];
            --j;
        }
        samples[j] = value;
    }
    return samples[count/2];
}

static void start_repeat(uint64_t entry, unsigned count)
{
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, REPEAT));
    HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, 0x3c5));
    HV(hv_vcpu_set_reg(cpu, HV_REG_X19, VA + 4 * PAGE));
    HV(hv_vcpu_set_reg(cpu, HV_REG_X20, entry));
    HV(hv_vcpu_set_reg(cpu, HV_REG_X21, count));
    HV(hv_vcpu_set_reg(cpu, HV_REG_X22, 1));
}

static void measure_pair(State *state)
{
    enum { RUNS = 11, COUNT = 500000 };
    uint64_t times[2][RUNS];
    CHECK(hvf_link_prepare(&pairs[BENCH_CC], &guest).status == STEP_OK);
    const uint32_t increment = 7;
    memcpy(guest.ram + 0x100, &increment, 4);
    for (unsigned trial = 0; trial <= RUNS; ++trial) {
        for (unsigned order = 0; order < 2; ++order) {
            unsigned direct = (trial + order) & 1;
            *state = (State){ .gpr = {0, 1, increment, 5, [6] = 0x6100, [7] = 0x7100, [9] = 1} };
            start_repeat(direct ? pairs[BENCH_CC].entry : SPILL, COUNT);
            uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
            run_until_break(0);
            uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
            CHECK(!reg(HV_REG_X0) && !reg(HV_REG_X21));
            uint32_t expected = 5 + COUNT * increment;
            CHECK(state->gpr[3] == expected && !state->gpr[1] && state->gpr[8] == COUNT);
            CHECK(!memcmp(guest.ram + 0x1100, &expected, 4));
            if (trial)
                times[direct][trial-1] = elapsed;
        }
    }
    double spill = (double)median_time(times[0], RUNS) / COUNT;
    double direct = (double)median_time(times[1], RUNS) / COUNT;
    printf("HVF pair median ns/call: spill %.3f, resident %.3f (%.3fx)\n", spill, direct, spill/direct);
}

static bool protect_guest(void *context, uint64_t offset, size_t bytes, bool writable)
{
    (void)context;
    return hv_vm_protect(GUEST + offset, bytes, HV_MEMORY_READ |
                         (writable ? HV_MEMORY_WRITE : 0)) == HV_SUCCESS;
}

// This fault exits directly to the host. No EL1 exception frame was made.
static X86Step handle_write(uint64_t *data, State *state, MoveExit *saved)
{
    CHECK(hvf_watch_current(&watch, active, &guest));
    unsigned kind = hvf_watch_kind(&watch, event->exception.physical_address - GUEST);
    CHECK(kind);
    *saved = capture_move_at(state, 0x202, reg(HV_REG_PC), reg(HV_REG_CPSR));
    CHECK(saved->frame.gpr[7] == X86_BASE + event->exception.virtual_address - VA);
    CHECK(hvf_watch_end(&watch));
    // A page-table edit can also invalidate existing shadow data mappings.
    if (kind & HVF_WATCH_TABLE) {
        memset(data, 0, 3 * sizeof(*data));
        invalidate();
    }
    X86Step step = resume_move(saved);
    if (step.status == STEP_OK)
        CHECK(hvf_watch_begin(&watch, active, &guest, protect_guest, NULL));
    return step;
}

static void guarded_store(uint64_t *data, State *state, unsigned dst, unsigned physical,
                          uint32_t value, unsigned kind, bool changed)
{
    uint32_t before;
    memcpy(&before, guest.ram + physical, 4);
    CHECK(before != value);
    uint64_t version = active->generation;
    start_copy(state, 1, 0x6100, dst);
    state->gpr[2] = 1;
    state->gpr[3] = value - 1;
    // Independent reference, including the exact register frame at the store.
    uint64_t ram[4 * SIZE / 8];
    memcpy(ram, guest.ram, sizeof(ram));
    X86Memory memory = { (uint8_t *)ram, sizeof(ram), guest.cr3 };
    X86Frame ref = { .rip = active->rip, .rflags = 0x202 };
    memcpy(ref.gpr, state->gpr, sizeof(ref.gpr));
    for (unsigned i = 0; i < 2; ++i)
        CHECK(x86_step(&memory, &ref).status == STEP_OK);
    CHECK(ref.rip == active->rip + 5 && ref.gpr[3] == value);

    uint64_t syn = run_exception();
    CHECK((syn >> 26) == 0x24 && (syn & 64));
    CHECK(event->exception.physical_address == GUEST + physical);
    CHECK(event->exception.virtual_address == VA + dst - X86_BASE);
    CHECK(hvf_watch_kind(&watch, physical) == kind);
    CHECK(!memcmp(guest.ram + physical, &before, 4));
    MoveExit saved;
    X86Step step = handle_write(data, state, &saved);
    CHECK(x86_step(&memory, &ref).status == STEP_OK);
    CHECK(!saved.length && !memcmp(&saved.frame, &ref, sizeof(ref)));
    CHECK(!memcmp(memory.ram + physical, &value, 4));
    // The post-store fetch sets the accessed bit in a replacement PTE.
    uint32_t observed = value | (kind == HVF_WATCH_TABLE ? 0x20 : 0);
    CHECK(!memcmp(guest.ram + physical, &observed, 4));
    if (changed) {
        CHECK(step.status == STEP_REDISPATCH && step.address == active->rip + 7);
        CHECK(!active->words && !watch.count);
    } else {
        CHECK(step.status == STEP_OK && hvf_watch_current(&watch, active, &guest));
        run_until_break(0);
        CHECK(!reg(HV_REG_X0) && !state->gpr[1] && active->generation == version);
        CHECK(hvf_watch_end(&watch));
    }
    for (unsigned i = 0; i < 4 && ref.rip != active->rip + active->length; ++i) {
        CHECK(x86_step(&memory, &ref).status == STEP_OK);
        if (changed)
            CHECK(x86_step(&guest, &saved.frame).status == STEP_OK);
    }
    CHECK(ref.rip == active->rip + active->length && !ref.gpr[1]);
    CHECK(!memcmp(ref.gpr, changed ? saved.frame.gpr : state->gpr, sizeof(ref.gpr)));
    CHECK(!memcmp(guest.ram, ram, sizeof(ram)));
}

// Baseline for measuring the cost of separate protection calls.
static bool protect_separately(void *context, uint64_t offset, size_t bytes, bool writable)
{
    for (size_t i = 0; i < bytes; i += SIZE)
        CHECK(protect_guest(context, offset + i, SIZE, writable));
    return true;
}

// Measure host validation separately from vCPU execution. Both setup
// timings include a full validation and restoring the original permissions.
static void measure_watch(void)
{
    enum { RUNS = 11, COUNT = 20000, BATCHES = 100 };
    uint64_t samples[4][RUNS];
    for (unsigned trial = 0; trial <= RUNS; ++trial) {
        for (unsigned order = 0; order < 4; ++order) {
            unsigned mode = (trial + order) % 4;
            if (mode == 1)
                CHECK(hvf_watch_begin(&watch, active, &guest, protect_guest, NULL));
            uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
            if (!mode) {
                for (unsigned i = 0; i < COUNT; ++i)
                    CHECK(hvf_link_prepare(active, &guest).status == STEP_OK);
            } else if (mode == 1) {
                for (unsigned i = 0; i < COUNT; ++i)
                    CHECK(hvf_watch_current(&watch, active, &guest));
            } else {
                HVFProtect protect = mode == 2 ? protect_separately : protect_guest;
                for (unsigned i = 0; i < BATCHES; ++i) {
                    CHECK(hvf_watch_begin(&watch, active, &guest, protect, NULL));
                    CHECK(hvf_watch_end(&watch));
                }
            }
            uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
            if (mode == 1)
                CHECK(hvf_watch_end(&watch));
            if (trial)
                samples[mode][trial-1] = elapsed;
        }
    }
    printf("HVF host validation median ns: full %.2f, guarded %.2f, arm + disarm separate %.2f, combined %.2f\n",
           (double)median_time(samples[0], RUNS) / COUNT,
           (double)median_time(samples[1], RUNS) / COUNT,
           (double)median_time(samples[2], RUNS) / BATCHES,
           (double)median_time(samples[3], RUNS) / BATCHES);
}

static void watched_pairs(uint64_t *data, State *state)
{
    active = &pairs[2];
    measure_watch();
    uint64_t original[4];
    memcpy(original, pte + 6, sizeof(original));
    pte[6] = 12 * PAGE | 7; // unrelated data
    pte[7] = 3 * PAGE | 7;  // writable alias of executable page 9
    pte[8] = 7 * PAGE | 7;  // writable alias of page table
    switch_root(data, SIZE);
    for (unsigned i = 0; i < 3; ++i) {
        X86Walk map = x86_walk(&guest, X86_BASE + i * PAGE, X86_WRITE, true);
        CHECK(map.status == X86_MAPPED && map.dirty);
        replace_mapping(&data[i], (GUEST + map.physical) | (3ull << 53) | 0x703);
    }
    CHECK(hvf_watch_begin(&watch, active, &guest, protect_guest, NULL));
    CHECK(watch.count == 2 && !hvf_watch_kind(&watch, 12 * PAGE));
    uint64_t version = active->generation;
    for (unsigned i = 0; i < 1024; ++i) {
        start_copy(state, 1, 0x6100, 0x6200);
        state->gpr[3] = i;
        run_until_break(0);
        CHECK(!reg(HV_REG_X0) && state->gpr[3] == i + 4);
    }
    CHECK(active->generation == version);
    guarded_store(data, state, 0x7f00, 3 * PAGE + 0xf00, 42, HVF_WATCH_CODE, false);
    CHECK(hvf_link_current(active, &guest, version));

    CHECK(hvf_watch_begin(&watch, active, &guest, protect_guest, NULL));
    guarded_store(data, state, 0x7080, 3 * PAGE + 0x80, 0x8bd32948, HVF_WATCH_CODE, true);
    CHECK(hvf_watch_begin(&watch, active, &guest, protect_guest, NULL));
    start_copy(state, 1, 0x6100, 0x6200);
    state->gpr[2] = 1;
    state->gpr[3] = 10;
    run_until_break(0);
    CHECK(!reg(HV_REG_X0) && state->gpr[3] == 9 && active->generation == version + 1);
    CHECK(hvf_watch_end(&watch));

    // Keep SUB on a spare page. Restore ADD, then change the mapping in flight.
    memcpy(guest.ram + 13 * PAGE, guest.ram + 3 * PAGE, PAGE);
    guest.ram[3 * PAGE + 0x81] = 1;
    CHECK(hvf_watch_begin(&watch, active, &guest, protect_guest, NULL));
    CHECK(active->generation == version + 2);
    guarded_store(data, state, 0x8048, 7 * PAGE + 72, 13 * PAGE | 5, HVF_WATCH_TABLE, true);
    CHECK(!data[0] && !data[1] && !data[2]);
    // Use the old code granule for data. Each native call must run
    // SUB from the new page and store with no further exits to the host.
    X86Walk old = x86_walk(&guest, 0x7000, X86_WRITE, true);
    CHECK(old.status == X86_MAPPED && old.physical == 3 * PAGE && old.dirty);
    replace_mapping(&data[1], (GUEST + old.physical) | (3ull << 53) | 0x703);
    uint32_t delta = 3;
    memcpy(guest.ram + old.physical + 0xe04, &delta, 4);
    CHECK(hvf_watch_begin(&watch, active, &guest, protect_guest, NULL));
    CHECK(active->generation == version + 3 && active->source.bytes[1] == 0x29);
    CHECK(!hvf_watch_kind(&watch, 3 * PAGE));
    CHECK(hvf_watch_kind(&watch, 13 * PAGE) == HVF_WATCH_CODE);
    enum { COUNT = 65536 };
    *state = (State){ .gpr = {0, 1, delta, COUNT * delta + 9, [6] = 0x7e04, [7] = 0x7e00, [9] = 1} };
    start_repeat(active->entry, COUNT);
    run_until_break(0);
    CHECK(!reg(HV_REG_X0) && !reg(HV_REG_X21));
    CHECK(state->gpr[3] == 9 && state->gpr[8] == COUNT);
    CHECK(!memcmp(guest.ram + old.physical + 0xe00, &state->gpr[3], 4));
    CHECK(hvf_watch_end(&watch));
    CHECK(hvf_link_current(active, &guest, version + 3));

    memcpy(pte + 6, original, sizeof(original));
    switch_root(data, SIZE);
    CHECK(hvf_link_prepare(active, &guest).status == STEP_OK);
    active = &copy_loop;
    puts("PASS stage-2 watch: 1024 clean dispatches, nearby store resumed, code and PTE traps, 65536 remapped calls");
}

// The hardware already checked the shadow address. Confirm its guest
// translation and permissions before completing a simple MOV in place.
static bool group_move(uint64_t *data, MoveExit *saved, unsigned *retired)
{
    uint64_t physical = event->exception.physical_address - GUEST;
    const HVFLink *link = saved->link;
    uint64_t offset = saved->frame.rip - link->rip;
    if (!hvf_watch_current(&watch, link, &guest) || link->generation != saved->generation ||
        (saved->length != 2 && saved->length != 3) || offset >= link->length ||
        saved->length > link->length - offset)
        return false;
    const uint8_t *p = link->source.bytes + offset;
    unsigned rex = saved->length == 3 ? *p++ : 0;
    if ((saved->length == 3 && (rex & 0xf0) != 0x40) || p[0] != 0x89 || p[1] >= 64 ||
        (p[1] & 7) == 4 || (p[1] & 7) == 5)
        return false;
    uint64_t linear = saved->frame.gpr[(p[1] & 7) | ((rex & 1) << 3)];
    uint64_t value = saved->frame.gpr[((p[1] >> 3) & 7) | ((rex & 4) << 1)];
    if (linear != X86_BASE + event->exception.virtual_address - VA ||
        !hvf_watch_store(&watch, &guest, linear, physical, value, rex & 8 ? 8 : 4, retired))
        return false;
    if (hvf_watch_kind(&watch, physical) & HVF_WATCH_TABLE) {
        memset(data, 0, 3 * sizeof(*data));
        invalidate();
    }
    saved->frame.rip += saved->length;
    saved->length = 0;
    if (hvf_watch_current(&watch, link, &guest))
        restore_move(saved);
    return true;
}

static unsigned group_store(uint64_t *data, State *state, unsigned dst, uint32_t value)
{
    start_copy(state, 1, 0x6100, dst);
    state->gpr[2] = 1;
    state->gpr[3] = value - 1;
    uint64_t syn = run_exception();
    CHECK((syn >> 26) == 0x24 && (syn & 64));
    MoveExit saved = capture_move_at(state, 0x202, reg(HV_REG_PC), reg(HV_REG_CPSR));
    unsigned retired;
    CHECK(group_move(data, &saved, &retired));
    CHECK(!saved.length && saved.frame.rip == active->rip + 7);
    CHECK(hvf_watch_current(&watch, active, &guest));
    run_until_break(0);
    CHECK(!reg(HV_REG_X0) && state->gpr[3] == value && !state->gpr[1]);
    return retired;
}

static void shared_pairs(uint64_t *data, State *state)
{
    HVFLink *links[16];
    uint64_t versions[16], original[3];
    memcpy(original, pte + 6, sizeof(original));
    pte[6] = 12 * PAGE | 7;
    pte[7] = 3 * PAGE | 7;
    pte[8] = 7 * PAGE | 7;
    switch_root(data, SIZE);
    for (unsigned i = 0; i < 3; ++i) {
        X86Walk map = x86_walk(&guest, X86_BASE + i * PAGE, X86_WRITE, true);
        CHECK(map.status == X86_MAPPED && map.dirty);
        replace_mapping(&data[i], (GUEST + map.physical) | (3ull << 53) | 0x703);
    }
    for (unsigned i = 0; i < 16; ++i) {
        links[i] = &pairs[i];
        versions[i] = pairs[i].generation;
    }
    enum { RUNS = 11, BATCHES = 32 };
    uint64_t samples[2][RUNS];
    for (unsigned t = 0; t <= RUNS; ++t) {
        for (unsigned j = 0; j < 2; ++j) {
            unsigned group = (j + t) % 2;
            uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
            for (unsigned b = 0; b < BATCHES; ++b) {
                if (group) {
                    CHECK(hvf_watch_group(&watch, links, 16, &guest, protect_guest, NULL));
                    CHECK(hvf_watch_end(&watch));
                } else {
                    for (unsigned i = 0; i < 16; ++i) {
                        CHECK(hvf_watch_begin(&watch, links[i], &guest, protect_guest, NULL));
                        CHECK(hvf_watch_end(&watch));
                    }
                }
            }
            uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
            if (t)
                samples[group][t-1] = elapsed;
        }
    }
    printf("HVF 16 pairs median ns for setup + teardown: separate %.2f, shared %.2f\n",
           (double)median_time(samples[0], RUNS) / BATCHES,
           (double)median_time(samples[1], RUNS) / BATCHES);
    CHECK(hvf_watch_group(&watch, links, 16, &guest, protect_guest, NULL));
    CHECK(watch.count == 2);
    active = links[2];
    for (unsigned i = 0; i < 256; ++i)
        CHECK(!group_store(data, state, 0x7f00, i + 1));
    // The 7th program is edited via its alias. Keep every other pair live.
    CHECK(group_store(data, state, 0x7100, 0x8bd32948) == (1u << 6));
    for (unsigned i = 0; i < 16; ++i) {
        CHECK(hvf_watch_current(&watch, links[i], &guest) == (i != 6));
        if (i == 6)
            continue;
        active = links[i];
        start_copy(state, 1, 0x6100, 0x6200);
        state->gpr[3] = 10;
        run_until_break(0);
        CHECK(!reg(HV_REG_X0) && state->gpr[3] == ((i & 1) ? 6 : 14));
    }
    CHECK(hvf_watch_end(&watch));
    for (unsigned i = 0; i < 16; ++i)
        CHECK(hvf_link_current(links[i], &guest, versions[i]) == (i != 6));
    CHECK(hvf_watch_group(&watch, links, 16, &guest, protect_guest, NULL));
    active = links[6];
    start_copy(state, 1, 0x6100, 0x6200);
    state->gpr[3] = 10;
    run_until_break(0);
    CHECK(!reg(HV_REG_X0) && state->gpr[3] == 6);
    CHECK(hvf_watch_end(&watch));
    for (unsigned i = 0; i < 16; ++i)
        CHECK(links[i]->generation == versions[i] + (i == 6));
    guest.ram[3 * PAGE + 0x101] = 1;
    memcpy(pte + 6, original, sizeof(original));
    switch_root(data, SIZE);
    CHECK(hvf_link_prepare(active, &guest).status == STEP_OK);
    active = &copy_loop;
    puts("PASS shared HVF watch: 256 neighboring stores, 1 edit, 15 live pairs, 1 rebuild");
}

static void relink_exit(uint64_t *data, State *state)
{
    HVFLink *link = &pairs[2];
    active = link;
    uint64_t version = link->generation;
    uint8_t *src = guest.ram + link->source.physical[0];
    switch_root(data, SIZE);
    replace_mapping(&data[0], GUEST | 0x783 | (3ull << 53));
    start_copy(state, 1, 0x6001, 0x7000);
    run_until_break(20);
    check_abort(3, 0x21, VA + 1);
    MoveExit load = capture_move(state, 0x202);
    X86Frame before = load.frame;
    src[1] = 0x29;
    X86Step step = resume_move(&load);
    CHECK(step.status == STEP_REDISPATCH && step.address == before.rip);
    CHECK(!link->words && !memcmp(&load.frame, &before, sizeof(before)));
    // Restoring the exact original bytes must not revive an old ARM PC.
    src[1] = 0x01;
    CHECK(hvf_link_prepare(link, &guest).status == STEP_OK && link->generation == version + 1);
    CHECK(resume_move(&load).status == STEP_REDISPATCH && link->words);

    // The store changes its own predecessor through a writable alias.
    // Leave this alias out of the direct ARM data mappings.
    uint64_t previous = pte[7];
    pte[7] = (3 * PAGE) | 7;
    start_copy(state, 1, 0x6000, 0x7001 + (link->rip & 4095));
    state->gpr[2] = 1;
    state->gpr[3] = 0x168bd328; // after ADD, write 29 d3 8b 16 over 01 d3 8b 16
    run_until_break(20);
    check_abort(5, 0x61, VA + PAGE + 1 + (link->rip & 4095));
    MoveExit store = capture_move(state, 0x202);
    step = resume_move(&store);
    CHECK(step.status == STEP_REDISPATCH && step.address == link->rip + 7);
    CHECK(!link->words && !store.length && store.frame.rip == step.address);
    CHECK(src[1] == 0x29 && (pte[7] & 0x40));
    // Finish the interrupted invocation from the next guest instruction.
    for (unsigned i = 0; i < 4 && store.frame.rip != link->rip + link->length; ++i)
        CHECK(x86_step(&guest, &store.frame).status == STEP_OK);
    CHECK(store.frame.rip == link->rip + link->length && !store.frame.gpr[1]);
    pte[7] = previous;
    replace_mapping(&data[1], (GUEST + PAGE) | 0x703 | (3ull << 53));
    start_copy(state, 1, 0x6000, 0x7000);
    state->gpr[2] = 1;
    state->gpr[3] = 10;
    run_until_break(0);
    CHECK(!reg(HV_REG_X0) && state->gpr[3] == 9 && link->generation == version + 2);
    CHECK(pairs[3].generation == 1 && hvf_link_current(&pairs[3], &guest, 1));
    active = &copy_loop;
    puts("PASS paused link: stale load refused, restored bytes did not revive exit, alias store committed once, neighbor reused");
}

// Split exactly at the link, on nonadjacent physical pages.
static void run_arithmetic(State *state, unsigned first, unsigned second, uint64_t version)
{
    start_copy(state, 2, 0, 0);
    CHECK(active->generation == version);
    state->gpr[2] = 3;
    state->gpr[3] = 10;
    state->gpr[8] = 20;
    state->gpr[9] = 4;
    X86Frame ref = { .rip = active->rip, .rflags = 0x202 };
    memcpy(ref.gpr, state->gpr, sizeof(ref.gpr));
    for (unsigned i = 0; i < 7; ++i)
        CHECK(x86_step(&guest, &ref).status == STEP_OK);
    run_until_break(0);
    CHECK(!reg(HV_REG_X0) && state->gpr[3] == first && state->gpr[8] == second);
    CHECK(ref.rip == active->rip + active->length);
    CHECK(!memcmp(ref.gpr, state->gpr, sizeof(ref.gpr)));
}

static void check_revoked(HVFLink *link, StepStatus status, unsigned error)
{
    X86Step step = hvf_link_prepare(link, &guest);
    CHECK(step.status == status && step.error == error && !link->words);
    if (status == STEP_PAGE_FAULT)
        CHECK(step.address == 0xc000);
    // Even a direct jump to the old slot must hit the revocation trap.
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, link->entry));
    HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, 0x3c5));
    run_until_break(HVF_REVOKED);
}

static void relink_pages(uint32_t *text, uint64_t *data, State *state)
{
    const uint8_t head[] = {0x48,0x01,0xd3}; // ADD RBX,RDX
    const uint8_t tail[] = {0x4d,0x01,0xc8, 0x48,0x83,0xe9,1, 0x75,0xf7}; // ADD R8,R9 / SUB RCX,1 / JNZ
    HVFLink link = { .entry = TEXT + 2 * PAGE, .rip = 0xbffd,
                     .length = sizeof(head) + sizeof(tail), .split = sizeof(head),
                     .code = text + 2 * PAGE / 4, .capacity = PAGE / 4 };
    active = &link;
    pte[11] = 12 * PAGE | 5;
    pte[12] = 14 * PAGE | 5;
    uint8_t *first = guest.ram + 13 * PAGE - sizeof(head);
    uint8_t *second = guest.ram + 14 * PAGE;
    memcpy(first, head, sizeof(head));
    memcpy(second, tail, sizeof(tail));
    run_arithmetic(state, 13, 28, 1);
    second[sizeof(tail)] ^= 1; // unrelated byte on the same page
    run_arithmetic(state, 13, 28, 1);

    // A guest MOV through a writable alias edits the successor's opcode.
    pte[10] = 14 * PAGE | 7;
    memcpy(guest.ram + 3 * PAGE + 0x800, (uint8_t[]){0x89,0x07}, 2);
    X86Frame writer = { .rip = 0x9800, .gpr = {0x48c8294d, [7] = 0xa000} };
    CHECK(x86_step(&guest, &writer).status == STEP_OK && second[1] == 0x29);
    run_arithmetic(state, 13, 12, 2);
    first[1] = 0x29;
    run_arithmetic(state, 7, 12, 3);
    // Identical bytes in a new mapping must still replace the identity.
    memcpy(first + PAGE, first, sizeof(head));
    pte[11] = 13 * PAGE | 5;
    run_arithmetic(state, 7, 12, 4);
    first[1] = 1; // old backing is no longer relevant
    run_arithmetic(state, 7, 12, 4);
    memcpy(second + PAGE, tail, sizeof(tail));
    pte[12] = 15 * PAGE | 5;
    run_arithmetic(state, 7, 28, 5);

    uint64_t *other = make_root(2 * SIZE);
    other[11] = pte[11];
    other[12] = pte[12];
    switch_root(data, 2 * SIZE);
    run_arithmetic(state, 7, 28, 6);
    other[12] = 14 * PAGE | 5;
    run_arithmetic(state, 7, 12, 7);
    switch_root(data, SIZE);
    run_arithmetic(state, 7, 28, 8);

    pte[12] |= UINT64_C(1) << 63;
    check_revoked(&link, STEP_PAGE_FAULT, 21);
    pte[12] = 15 * PAGE | 5;
    run_arithmetic(state, 7, 28, 9);
    pte[12] = 0;
    check_revoked(&link, STEP_PAGE_FAULT, 20);
    pte[12] = 15 * PAGE | 5;
    run_arithmetic(state, 7, 28, 10);
    pte[12] |= 2;
    check_revoked(&link, STEP_UNSUPPORTED, 0);
    pte[12] &= ~UINT64_C(2);
    run_arithmetic(state, 7, 28, 11);
    second[PAGE + 1] = 0xff; // invalid replacement must not retain the old pair
    check_revoked(&link, STEP_UNSUPPORTED, 0);
    second[PAGE + 1] = 1;
    run_arithmetic(state, 7, 28, 12);
    active = &copy_loop;
    puts("PASS linked retranslation: alias write, both pages, CR3, NX, missing page, writable code and decode failure");
}
#endif

static uint64_t access32(uint64_t va, bool write, uint32_t value, unsigned fault)
{
    HV(hv_vcpu_set_reg(cpu, HV_REG_X0, va));
    HV(hv_vcpu_set_reg(cpu, HV_REG_X1, value));
    HV(hv_vcpu_set_reg(cpu, HV_REG_PC, TEXT + (write ? 64 : 0)));
    HV(hv_vcpu_set_reg(cpu, HV_REG_CPSR, 0x3c5));
    run_until_break(fault ? 20 : 0);
    if (fault) {
        uint64_t esr = sysreg(HV_SYS_REG_ESR_EL1);
        CHECK((esr >> 26) == 0x25 && (esr & 63) == fault && ((esr >> 6) & 1) == write);
        CHECK(sysreg(HV_SYS_REG_FAR_EL1) == va);
    }
    uint64_t result;
    HV(hv_vcpu_get_reg(cpu, HV_REG_X1, &result));
    return result;
}

int main(void)
{
    HV(hv_vm_create(NULL));
    uint32_t *text = region(TEXT, HV_MEMORY_READ | HV_MEMORY_EXEC);
    uint64_t *l1 = region(TABLES, HV_MEMORY_READ);
    uint32_t *ram = region(RAM, HV_MEMORY_READ | HV_MEMORY_WRITE);
    uint64_t *l2 = l1 + 512, *code = l2 + 512, *data = code + 512;
    l1[0] = (TABLES + 4096) | 3;
    l2[2] = (TABLES + 8192) | 3;
    l2[3] = (TABLES + 12288) | 3;
    code[0] = TEXT | 0x783;
    CHECK(!leaf(RAM | 6) && !leaf(RAM | 3) && !leaf(RAM | 0x15) && !leaf(TABLES | 7));
    data[0] = leaf(RAM | 7);
    data[1] = leaf(RAM | 5);
    for (int i = 0; i < 2; i++) {
        // DSB ISHST, TLBI VMALLE1IS, DSB ISH, ISB, LDR/STR W1,[X0], BRK.
        uint32_t stub[] = {0xd5033a9f, 0xd508831f, 0xd5033b9f, 0xd5033fdf,
                           i ? 0xb9000001 : 0xb9400001, 0xd4200000};
        memcpy(text + i * 16, stub, sizeof(stub));
    }
    for (unsigned i = 0; i < 16; i++)
        text[512 + 32 * i] = 0xd4200000 | ((16 + i) << 5);
#ifdef PT_HVF_TEST
    check_exit_sites();
    emit_copy(text);
    code[1] = (TEXT + PAGE) | 0x783;
    code[2] = (TEXT + 2 * PAGE) | 0x783;
    emit_pairs(text);
    emit_comparison(text);
#endif
    __builtin___clear_cache((char *)text, (char *)text + 8192);
    HV(hv_vcpu_create(&cpu, &event, NULL));
    HV(hv_vcpu_set_trap_debug_exceptions(cpu, true));
    HV(hv_vcpu_set_sys_reg(cpu, HV_SYS_REG_MAIR_EL1, 0xff));
    HV(hv_vcpu_set_sys_reg(cpu, HV_SYS_REG_TCR_EL1,
                           28 | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23 | 2ull << 32));
    HV(hv_vcpu_set_sys_reg(cpu, HV_SYS_REG_TTBR0_EL1, TABLES));
    HV(hv_vcpu_set_sys_reg(cpu, HV_SYS_REG_VBAR_EL1, TEXT + 2048));
    HV(hv_vcpu_set_sys_reg(cpu, HV_SYS_REG_SCTLR_EL1, sysreg(HV_SYS_REG_SCTLR_EL1) | 0x1005));

    access32(VA, true, 42, 0);
    CHECK(ram[0] == 42 && access32(VA + 4096, false, 0, 0) == 42);
    access32(VA + 4096, true, 99, 15);
    CHECK(ram[0] == 42);
    access32(VA + 8192, false, 0, 7);
    data[1] = 0; // break before make, sole vCPU stopped
    access32(VA + 4096, false, 0, 7);
    data[1] = leaf((RAM + 4096) | 7);
    access32(VA + 4096, true, 123, 0);
    CHECK(ram[1024] == 123 && access32(VA, false, 0, 0) == 42);
#ifdef PT_HVF_TEST
    translated_copy(data, ram);
    paged_copy(data, (State *)(ram + 3072));
    interpreted_copy(data, (State *)(ram + 3072));
    mixed_copies(data, (State *)(ram + 3072));
    linked_pairs((State *)(ram + 3072));
    measure_pair((State *)(ram + 3072));
    linked_protection(data, (State *)(ram + 3072));
    watched_pairs(data, (State *)(ram + 3072));
    shared_pairs(data, (State *)(ram + 3072));
    relink_exit(data, (State *)(ram + 3072));
    relink_pages(text, data, (State *)(ram + 3072));
#endif
    HV(hv_vcpu_destroy(cpu));
    HV(hv_vm_destroy());
    free(text);
    free(l1);
    free(ram);
#ifdef PT_HVF_TEST
    free(guest.ram);
#endif
    puts("PASS HVF 4K alias, permission fault, translation faults, remap and neighbor");
}

