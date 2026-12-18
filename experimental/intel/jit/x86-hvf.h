// SPDX-License-Identifier: GPL-2.0-or-later
// Apple Silicon Hypervisor.framework (HVF) Stage-2 + EL1 4 KiB shadow MMU
// execution engine for 32-bit compatibility user mode (!wide && user).
// Included by x86-dbt.c when PT_X86_HVF is defined.
#pragma once
#ifdef PT_X86_HVF
#include <Hypervisor/Hypervisor.h>
#include <math.h>

enum {
    HVF_SLOTS         = 32,
    HVF_SETS          = 65536,
    HVF_WAYS          = 4,
    HVF_L3_POOL_PAGES = 4096,               // 16 MiB of 4 KiB L3 tables (8 GiB coverage)
    HVF_ARENA_WORDS   = 32 << 20,           // 128 MiB HVF code arena (100% within ±32M B range)
    HVF_L1JC_STRIDE   = 135168u,            // 33 * 4 KiB (>= sizeof(FastL1JC))
    HVF_L2JC_STRIDE   = 561152u,            // 137 * 4 KiB (>= sizeof(FastL2JC))

    HVF_O_VEC         = 0x0000000u,         // 4 KiB EL1 exception vectors
    HVF_O_TLBI        = 0x0001000u,         // 4 KiB TLBI stubs (vmalle1is, vae1is, aside1is)
    HVF_O_SYS         = 0x0002000u,         // 4 KiB X86System shadow
    HVF_O_SLICE       = 0x0003000u,         // 4 KiB Slice shadow
    HVF_O_PT_ROOTS    = 0x0004000u,         // 32 * 5 * 4 KiB = 640 KiB (L1 + 4x L2 per slot)
    HVF_O_L1JC        = 0x00B0000u,         // 32 * HVF_L1JC_STRIDE = 0x420000
    HVF_O_L2JC        = 0x04D0000u,         // 32 * HVF_L2JC_STRIDE = 0x1120000
    HVF_O_L3_POOL     = 0x1600000u,         // 4096 * 4 KiB = 16 MiB (0x1000000)
    HVF_O_CODE        = 0x2600000u,         // 128 MiB ARM64 code arena (0x8000000)
    HVF_ENG_SIZE      = HVF_O_CODE + (HVF_ARENA_WORDS * 4u)
};

#define HVF_ENG_VA (UINT64_C(8) << 30)      // 8 GiB VA/IPA (above 0..4 GiB guest VA + 4..5 GiB alias)

_Static_assert(sizeof(X86System) <= 4096, "X86System exceeds HVF_O_SYS page");
_Static_assert(sizeof(Slice) <= 4096, "Slice exceeds HVF_O_SLICE page");
_Static_assert(sizeof(FastL1JC) <= HVF_L1JC_STRIDE, "FastL1JC exceeds HVF_L1JC_STRIDE");
_Static_assert(sizeof(FastL2JC) <= HVF_L2JC_STRIDE, "FastL2JC exceeds HVF_L2JC_STRIDE");
_Static_assert(HVF_O_PT_ROOTS + HVF_SLOTS * 5u * 4096u <= HVF_O_L1JC, "HVF PT roots overlap L1JC");
_Static_assert(HVF_O_L1JC + HVF_SLOTS * HVF_L1JC_STRIDE <= HVF_O_L2JC, "HVF L1JC overlaps L2JC");
_Static_assert(HVF_O_L2JC + HVF_SLOTS * HVF_L2JC_STRIDE <= HVF_O_L3_POOL, "HVF L2JC overlaps L3 pool");
_Static_assert((HVF_ENG_SIZE & 16383u) == 0, "HVF_ENG_SIZE must be 16 KiB aligned");
_Static_assert(HVF_ENG_SIZE <= (1u << 30), "HVF engine exceeds single 1 GiB L1 block");

typedef struct {
    uint32_t arena_word, arena_words;
    uint16_t arm_off[MAX_INS + 1];
    uint8_t offsets[MAX_INS];
    uint8_t bytes[MAX_BYTES];
} HVFBlockData;

typedef struct {
    uint64_t pc;
    uint32_t valid_gen;
    uint32_t flags;
    uint8_t len, count, heat;
    uint64_t entry_va;
    HVFBlockData *data;
} HVFBlock;

typedef struct {
    uint32_t start_word, end_word;
    uint32_t pc;
    uint8_t count;
    uint8_t offsets[MAX_INS];
    uint16_t arm_off[MAX_INS + 1];
} HVFAllocEntry;

typedef struct {
    bool valid, pt_dirty, code_dirty;
    bool jc_has_math;
    uint64_t cr3, cr0, cr4, efer, lru;
    uint32_t mxcsr_ctl, valid_tag;
    unsigned asid;
    FastL1JC *l1;
    FastL2JC *l2;
} HVFSlot;

typedef struct X86HVF {
    hv_vcpu_t vcpu;
    hv_vcpu_exit_t *exit;
    uint8_t *eng;
    uint8_t *guest_ram;
    size_t guest_size;
    bool vm_ok, ram_mapped, as16, disabled;
    bool pt_dirty, code_dirty, arena_dirty;
    unsigned asid_next, asid_last;
    unsigned l3_used;
    uint32_t tramp[TRAMP_COUNT];
    uint32_t *code;
    uint32_t code_used, tramp_words;
    uint64_t slot_clock, last_ttbr, last_x15;
    uint64_t last_abort_pc, last_abort_cr3;
    uint32_t slot_tag_gen;
    HVFSlot slots[HVF_SLOTS];
    HVFBlock blocks[HVF_SETS][HVF_WAYS];
    HVFBlockData *block_data;
    HVFAllocEntry *alloc_order;
    unsigned alloc_count, alloc_cap;
    PendingLink links[LINK_SETS][LINK_WAYS];
    uint64_t stats_entries, stats_steps, stats_faults_filled, stats_faults_exit, stats_flushes;
} X86HVF;

static inline uint64_t *hvf_slot_l1(X86HVF *h, unsigned s)
{
    return (uint64_t *)(h->eng + HVF_O_PT_ROOTS + (size_t)s * 5u * 4096u);
}

static inline uint64_t *hvf_slot_l2(X86HVF *h, unsigned s, unsigned g)
{
    return (uint64_t *)(h->eng + HVF_O_PT_ROOTS + ((size_t)s * 5u + 1u + g) * 4096u);
}

static inline uint64_t hvf_eng_ipa(const X86HVF *h, const void *p)
{
    return HVF_ENG_VA + (uint64_t)((const uint8_t *)p - h->eng);
}

static inline void hvf_run_tlbi_stub(X86HVF *h, uint32_t stub_off, uint64_t arg0)
{
    uint64_t saved_x0 = 0;
    hv_vcpu_get_reg(h->vcpu, HV_REG_X0, &saved_x0);
    hv_vcpu_set_reg(h->vcpu, HV_REG_X0, arg0);
    hv_vcpu_set_reg(h->vcpu, HV_REG_PC, HVF_ENG_VA + HVF_O_TLBI + stub_off);
    hv_vcpu_set_reg(h->vcpu, HV_REG_CPSR, 0x3c5);
    for (unsigned tries = 0; tries < 64; tries++) {
        if (hv_vcpu_run(h->vcpu) != HV_SUCCESS) break;
        if (h->exit->reason == HV_EXIT_REASON_EXCEPTION) break;
    }
    hv_vcpu_set_reg(h->vcpu, HV_REG_X0, saved_x0);
}

static inline void hvf_tlbi_all(X86HVF *h)
{
    hvf_run_tlbi_stub(h, 0x00, 0);
}

static inline void hvf_tlbi_va(X86HVF *h, unsigned asid, uint32_t va)
{
    uint64_t op = ((uint64_t)asid << 48) | ((uint64_t)(va >> 12) & UINT64_C(0xfffffffffff));
    hvf_run_tlbi_stub(h, 0x40, op);
    if (va < (1u << 30)) {
        uint64_t alias = ((uint64_t)asid << 48) | ((((uint64_t)va + (UINT64_C(4) << 30)) >> 12) & UINT64_C(0xfffffffffff));
        hvf_run_tlbi_stub(h, 0x40, alias);
    }
}

static inline unsigned hvf_alloc_asid(X86HVF *h)
{
    if (h->asid_next > h->asid_last) {
        hvf_tlbi_all(h);
        h->asid_next = 2;
        for (unsigned i = 0; i < HVF_SLOTS; i++) {
            if (h->slots[i].valid) h->slots[i].asid = h->asid_next++;
        }
    }
    return h->asid_next++;
}

static inline void hvf_slot_clear_pt(X86HVF *h, HVFSlot *sl)
{
    unsigned si = (unsigned)(sl - h->slots);
    memset(hvf_slot_l2(h, si, 0), 0, 4u * 4096u);
    sl->asid = hvf_alloc_asid(h);
    sl->pt_dirty = false;
}

static inline void hvf_slot_clear_code(X86HVF *h, HVFSlot *sl)
{
    l1_jc_flush(sl->l1);
    l2_jc_flush(sl->l2);
    sl->jc_has_math = false;
    if (sl->valid) {
        if (++h->slot_tag_gen == 0) {
            for (unsigned s = 0; s < HVF_SETS; s++)
                for (unsigned w = 0; w < HVF_WAYS; w++) h->blocks[s][w].valid_gen = 0;
            memset(h->links, 0, sizeof h->links);
            h->slot_tag_gen = 1;
        }
        sl->valid_tag = h->slot_tag_gen;
    }
    sl->code_dirty = false;
}

static inline void hvf_flush_all_pt_now(X86HVF *h)
{
    for (unsigned i = 0; i < HVF_SLOTS; i++) {
        memset(hvf_slot_l2(h, i, 0), 0, 4u * 4096u);
        h->slots[i].pt_dirty = false;
    }
    h->l3_used = 0;
    hvf_tlbi_all(h);
    h->asid_next = 2;
    for (unsigned i = 0; i < HVF_SLOTS; i++) {
        if (h->slots[i].valid) h->slots[i].asid = h->asid_next++;
    }
    h->pt_dirty = false;
}

static inline void hvf_flush_all_code_now(X86HVF *h)
{
    for (unsigned i = 0; i < HVF_SLOTS; i++)
        hvf_slot_clear_code(h, &h->slots[i]);
    h->code_dirty = false;
}

static inline void hvf_flush_arena_now(X86HVF *h)
{
    hvf_flush_all_code_now(h);
    for (unsigned s = 0; s < HVF_SETS; s++)
        for (unsigned w = 0; w < HVF_WAYS; w++) {
            HVFBlockData *d = h->blocks[s][w].data;
            h->blocks[s][w] = (HVFBlock){ .data = d };
        }
    memset(h->links, 0, sizeof h->links);
    h->code_used = h->tramp_words;
    h->alloc_count = 0;
    h->arena_dirty = false;
    h->stats_flushes++;
}

// PT_NO_SIMD-safe coherence notification hooks (zero HVF syscalls!)
static inline PT_NO_SIMD void hvf_mark_pt_dirty(X86HVF *h)
{
    if (h) h->pt_dirty = true;
}

static inline PT_NO_SIMD void hvf_mark_code_dirty(X86HVF *h)
{
    if (h) h->code_dirty = true;
}

static inline PT_NO_SIMD void hvf_mark_all_dirty(X86HVF *h)
{
    if (h) { h->pt_dirty = true; h->code_dirty = true; }
}

static inline PT_NO_SIMD void hvf_mark_arena_dirty(X86HVF *h)
{
    if (h) { h->pt_dirty = true; h->code_dirty = true; h->arena_dirty = true; }
}

static inline PT_NO_SIMD void hvf_mark_cr3_dirty(X86HVF *h, uint64_t cr3, bool code)
{
    if (!h) return;
    for (unsigned i = 0; i < HVF_SLOTS; i++) {
        if (h->slots[i].valid && h->slots[i].cr3 == cr3) {
            h->slots[i].pt_dirty = true;
            if (code) h->slots[i].code_dirty = true;
        }
    }
}

static void hvf_init_trampolines(X86HVF *h)
{
    Emit e = {0};
    // TRAMP_ENTER: x19=SYS_VA, x20=SLICE_VA, x15=L1JC_VA; loads entry_va/budget from Slice & zeros FPSR
    h->tramp[TRAMP_ENTER] = e.len;
    transfer(&e, false, 0, 20, offsetof(Slice, exit_block), 8);
    transfer(&e, false, 12, 20, offsetof(Slice, remaining), 8);
    word(&e, 0xd51b443fu); // msr fpsr,xzr
    word(&e, 0xa9405a75u); // ldp x21,x22,[x19,#0]
    word(&e, 0xa9416277u); // ldp x23,x24,[x19,#16]
    word(&e, 0xa9426a79u); // ldp x25,x26,[x19,#32]
    word(&e, 0xa943727bu); // ldp x27,x28,[x19,#48]
    word(&e, 0x91000269u | ((uint32_t)offsetof(X86System, xmm) << 10)); // add x9,x19,#xmm
    emit_xmm_sync(&e, false, 9);
    word(&e, 0xd61f0000u); // br x0

    // TRAMP_DISPATCH: pure ARM64 2-way L2 jump cache lookup + L1 refill (same layout as host DBT!)
    h->tramp[TRAMP_DISPATCH] = e.len;
    transfer(&e, false, 16, 20, offsetof(Slice, l2_jc), 8);
    word(&e, 0xca423849u); // eor x9,x2,x2,lsr #14
    word(&e, 0x92403529u); // and x9,x9,#16383
    word(&e, 0x8b091609u); // add x9,x16,x9,lsl #5
    word(&e, 0xa9402d2au); // ldp x10,x11,[x9]
    word(&e, 0xeb02015fu); // cmp x10,x2
    word(&e, 0x54000080u); // b.eq +16
    word(&e, 0xa9412d2au); // ldp x10,x11,[x9,#16]
    word(&e, 0xeb02015fu); // cmp x10,x2
    word(&e, 0x540000c1u); // b.ne +24
    word(&e, 0xca423449u); // eor x9,x2,x2,lsr #13
    word(&e, 0x92403129u); // and x9,x9,#8191
    word(&e, 0x8b0911e9u); // add x9,x15,x9,lsl #4
    word(&e, 0xa9002d22u); // stp x2,x11,[x9]
    word(&e, 0xd61f0160u); // br x11
    transfer(&e, true, 2, 19, RIP, 8);
    word(&e, 0xd2800000u); // movz x0,#0 (exit_reason=0)
    // Fall through into TRAMP_EXIT.

    // TRAMP_EXIT: store live guest regs + remaining budget + exit_reason, then BRK #0!
    h->tramp[TRAMP_EXIT] = e.len;
    word(&e, 0xa9005a75u); // stp x21,x22,[x19,#0]
    word(&e, 0xa9016277u); // stp x23,x24,[x19,#16]
    word(&e, 0xa9026a79u); // stp x25,x26,[x19,#32]
    word(&e, 0xa903727bu); // stp x27,x28,[x19,#48]
    word(&e, 0x91000269u | ((uint32_t)offsetof(X86System, xmm) << 10));
    emit_xmm_sync(&e, true, 9);
    transfer(&e, true, 12, 20, offsetof(Slice, remaining), 8);
    transfer(&e, true, 0, 20, offsetof(Slice, exit_reason), 4);
    word(&e, 0xd4200000u); // brk #0 (clean exit to host!)

    // TRAMP_FLAGS: identical pure ARM64 lazy flag materializer!
    h->tramp[TRAMP_FLAGS] = e.len;
    transfer(&e, false, 17, 20, offsetof(Slice, fl_op), 8);
    transfer(&e, true, 31, 20, offsetof(Slice, fl_op), 8);
    transfer(&e, false, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0x71003a3fu); // cmp w17,#14
    unsigned br_not_sub32 = e.len;
    word(&e, 0x54000001u); // b.ne not_sub32
    word(&e, 0xa9452e8au); // ldp x10,x11,[x20,#80]
    word(&e, 0xd2800011u | ((CF | PF | AF | ZF | SF | OF) << 5));
    word(&e, 0x8a310129u); // bic x9,x9,x17
    word(&e, 0x6b0b0151u); // subs w17,w10,w11
    word(&e, 0x4a0b014au); // eor w10,w10,w11
    word(&e, 0x4a11014au); // eor w10,w10,w17
    word(&e, 0x121c014au); // and w10,w10,#0x10
    word(&e, 0xaa0a0129u); // orr x9,x9,x10
    word(&e, 0x1a9f27eau); // cset w10,cc
    word(&e, 0xaa0a0129u);
    word(&e, 0x1a9f17eau); // cset w10,eq
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57ebu); // cset w11,mi
    word(&e, 0xaa0b1d29u);
    word(&e, 0x1a9f77eau); // cset w10,vs
    word(&e, 0xaa0a2d29u);
    word(&e, 0x4a51122bu); // eor w11,w17,w17,lsr #4
    word(&e, 0x12000d6bu); // and w11,w11,#15
    word(&e, 0x5292cd2au); // movz w10,#0x9669
    word(&e, 0x1acb254au); // lsrv w10,w10,w11
    word(&e, 0xb37e0149u); // bfi x9,x10,#2,#1
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u); // ret
    e.words[br_not_sub32] |= (e.len - br_not_sub32) << 5;
    word(&e, 0x71002a3fu); // cmp w17,#10
    unsigned br_not_add32 = e.len;
    word(&e, 0x54000001u);
    word(&e, 0xa9452e8au);
    word(&e, 0xd2800011u | ((CF | PF | AF | ZF | SF | OF) << 5));
    word(&e, 0x8a310129u);
    word(&e, 0x2b0b0151u); // adds w17,w10,w11
    word(&e, 0x4a0b014au);
    word(&e, 0x4a11014au);
    word(&e, 0x121c014au);
    word(&e, 0xaa0a0129u);
    word(&e, 0x1a9f37eau); // cset w10,cs
    word(&e, 0xaa0a0129u);
    word(&e, 0x1a9f17eau);
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57ebu);
    word(&e, 0xaa0b1d29u);
    word(&e, 0x1a9f77eau);
    word(&e, 0xaa0a2d29u);
    word(&e, 0x4a51122bu);
    word(&e, 0x12000d6bu);
    word(&e, 0x5292cd2au);
    word(&e, 0x1acb254au);
    word(&e, 0xb37e0149u);
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u);
    e.words[br_not_add32] |= (e.len - br_not_add32) << 5;
    word(&e, 0x71001a3fu); // cmp w17,#6
    unsigned br_not_log32 = e.len;
    word(&e, 0x54000001u);
    transfer(&e, false, 17, 20, offsetof(Slice, fl_res), 4);
    word(&e, 0xd280000au | ((CF | PF | AF | ZF | SF | OF) << 5));
    word(&e, 0x8a2a0129u);
    word(&e, 0x7100023fu);
    word(&e, 0x1a9f17eau);
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57ebu);
    word(&e, 0xaa0b1d29u);
    word(&e, 0x4a51122bu);
    word(&e, 0x12000d6bu);
    word(&e, 0x5292cd2au);
    word(&e, 0x1acb254au);
    word(&e, 0xb37e0149u);
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u);
    e.words[br_not_log32] |= (e.len - br_not_log32) << 5;
    word(&e, 0xd280000au | ((CF | PF | AF | ZF | SF | OF) << 5));
    word(&e, 0x721c023fu);
    word(&e, 0x54000060u);
    word(&e, 0xd280000au | ((PF | AF | ZF | SF | OF) << 5));
    word(&e, 0xb2410129u);
    word(&e, 0x8a2a0129u);
    transfer(&e, false, 10, 20, offsetof(Slice, fl_res), 8);
    word(&e, 0x4a4a114bu);
    word(&e, 0x12000d6bu);
    word(&e, 0x5292cd2au);
    word(&e, 0x1acb254au);
    word(&e, 0xb37e0149u);
    word(&e, 0x1200062au);
    unsigned br_shift = e.len;
    word(&e, 0x37280011u);
    word(&e, 0x7100095fu);
    unsigned br_slow_w = e.len;
    word(&e, 0x54000001u);
    word(&e, 0x7100223fu);
    unsigned br_arith32 = e.len;
    word(&e, 0x54000002u);
    transfer(&e, false, 10, 20, offsetof(Slice, fl_res), 4);
    word(&e, 0x7100015fu);
    word(&e, 0x1a9f17eau);
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57ebu);
    word(&e, 0xaa0b1d29u);
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u);
    e.words[br_arith32] |= (e.len - br_arith32) << 5;
    word(&e, 0xa9452e8au);
    word(&e, 0x721e023fu);
    unsigned br_sub32 = e.len;
    word(&e, 0x54000001u);
    word(&e, 0x2b0b0151u);
    word(&e, 0x4a0b014au);
    word(&e, 0x4a11014au);
    word(&e, 0x121c014au);
    word(&e, 0xaa0a0129u);
    word(&e, 0x1a9f37eau);
    unsigned br_fin32 = e.len;
    word(&e, 0x14000000u);
    e.words[br_sub32] |= (e.len - br_sub32) << 5;
    word(&e, 0x6b0b0151u);
    word(&e, 0x4a0b014au);
    word(&e, 0x4a11014au);
    word(&e, 0x121c014au);
    word(&e, 0xaa0a0129u);
    word(&e, 0x1a9f27eau);
    unsigned br_fin32b = e.len;
    word(&e, 0x14000000u);
    e.words[br_slow_w] |= (e.len - br_slow_w) << 5;
    word(&e, 0x5280010bu);
    word(&e, 0x1aca216bu);
    word(&e, 0x5280080au);
    word(&e, 0x4b0b014bu);
    word(&e, 0x7100223fu);
    unsigned br_arith = e.len;
    word(&e, 0x54000002u);
    transfer(&e, false, 10, 20, offsetof(Slice, fl_res), 8);
    word(&e, 0x9acb214au);
    word(&e, 0xf100015fu);
    word(&e, 0x1a9f17eau);
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57ebu);
    word(&e, 0xaa0b1d29u);
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u);
    e.words[br_arith] |= (e.len - br_arith) << 5;
    word(&e, 0x721e023fu);
    unsigned br_sub = e.len;
    word(&e, 0x54000001u);
    word(&e, 0xa945468au);
    word(&e, 0x9acb214au);
    word(&e, 0x9acb2231u);
    word(&e, 0xab11014au);
    word(&e, 0x1a9f37eau);
    unsigned br_fin = e.len;
    word(&e, 0x14000000u);
    e.words[br_sub] |= (e.len - br_sub) << 5;
    word(&e, 0xa945468au);
    word(&e, 0x9acb214au);
    word(&e, 0x9acb2231u);
    word(&e, 0xeb11014au);
    word(&e, 0x1a9f27eau);
    e.words[br_fin] |= (e.len - br_fin) & 0x3ffffffu;
    word(&e, 0xb6f80069u);
    word(&e, 0xd280000au);
    word(&e, 0x9240f929u);
    word(&e, 0xaa0a0129u);
    word(&e, 0x1a9f17eau);
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57ebu);
    word(&e, 0xaa0b1d29u);
    word(&e, 0x1a9f77eau);
    word(&e, 0xaa0a2d29u);
    word(&e, 0xa9452e8au);
    transfer(&e, false, 17, 20, offsetof(Slice, fl_res), 8);
    word(&e, 0x4a0b014au);
    word(&e, 0x4a11014au);
    word(&e, 0x121c014au);
    word(&e, 0xaa0a0129u);
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u);
    e.words[br_fin32] |= (e.len - br_fin32) & 0x3ffffffu;
    e.words[br_fin32b] |= (e.len - br_fin32b) & 0x3ffffffu;
    word(&e, 0xb6f80069u);
    word(&e, 0xd280000au);
    word(&e, 0x9240f929u);
    word(&e, 0xaa0a0129u);
    word(&e, 0x1a9f17eau);
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57ebu);
    word(&e, 0xaa0b1d29u);
    word(&e, 0x1a9f77eau);
    word(&e, 0xaa0a2d29u);
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u);
    e.words[br_shift] |= (e.len - br_shift) << 5;
    word(&e, 0x5280010bu);
    word(&e, 0x1aca216bu);
    word(&e, 0x5280080au);
    word(&e, 0x4b0b014bu);
    transfer(&e, false, 10, 20, offsetof(Slice, fl_res), 8);
    word(&e, 0x9acb214au);
    word(&e, 0xf100015fu);
    word(&e, 0x1a9f17eau);
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57f1u);
    word(&e, 0xaa111d29u);
    word(&e, 0xa945468au);
    word(&e, 0x9ad12551u);
    word(&e, 0x92400231u);
    word(&e, 0xaa110129u);
    transfer(&e, false, 17, 20, offsetof(Slice, fl_res), 8);
    word(&e, 0xca11014au);
    word(&e, 0x9acb214au);
    word(&e, 0xd37ffd4au);
    word(&e, 0xaa0a2d29u);
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u);

    // TRAMP_FAIL: x1=j, x2=b->pc, x3=b, x4=offsets[j], w16=count
    h->tramp[TRAMP_FAIL] = e.len;
    word(&e, 0x34000070u); // cbz w16,+12
    word(&e, 0x4b010210u); // sub w16,w16,w1
    word(&e, 0x8b10018cu); // add x12,x12,x16
    word(&e, 0x8b040042u); // add x2,x2,x4
    transfer(&e, true, 2, 19, RIP, 8);
    transfer(&e, true, 3, 20, offsetof(Slice, exit_block), 8);
    transfer(&e, true, 1, 20, offsetof(Slice, exit_ins), 4);
    word(&e, 0xd2800040u); // movz x0,#2
    word(&e, 0x14000000u | (((int32_t)h->tramp[TRAMP_EXIT] - (int32_t)e.len) & 0x3ffffffu));

    // TRAMP_BUDGET: RIP in x2
    h->tramp[TRAMP_BUDGET] = e.len;
    transfer(&e, true, 2, 19, RIP, 8);
    word(&e, 0xd2800020u); // movz x0,#1
    word(&e, 0x14000000u | (((int32_t)h->tramp[TRAMP_EXIT] - (int32_t)e.len) & 0x3ffffffu));

    memcpy(h->code, e.words, 4u * e.len);
    sys_icache_invalidate(h->code, 4u * e.len);
    h->tramp_words = e.len;
    h->code_used = e.len;
}

static X86HVF *x86_hvf_ensure(X86HVF **hp, X86Memory *mem)
{
    if (*hp) {
        X86HVF *h = *hp;
        if (h->disabled || !h->vm_ok) return NULL;
        if (h->ram_mapped && h->guest_ram == mem->ram && h->guest_size == mem->size) return h;
        // Guest RAM pointer or size changed: remap cleanly.
        if (h->ram_mapped) {
            hv_vm_unmap(0, h->guest_size);
            h->ram_mapped = false;
            hvf_flush_all_pt_now(h);
            hvf_flush_arena_now(h);
        }
        if (((uintptr_t)mem->ram & 16383u) || (mem->size & 16383u) || mem->size > (UINT64_C(4) << 30))
            return NULL;
        if (hv_vm_map(mem->ram, 0, mem->size, HV_MEMORY_READ | HV_MEMORY_WRITE) != HV_SUCCESS) {
            h->disabled = true;
            return NULL;
        }
        h->guest_ram = mem->ram;
        h->guest_size = mem->size;
        h->ram_mapped = true;
        return h;
    }
    X86HVF *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    *hp = h;
    const char *env = getenv("PT_XNU_HVF");
    if (env && atoi(env) == 0) { h->disabled = true; return NULL; }
    if (((uintptr_t)mem->ram & 16383u) || (mem->size & 16383u) || mem->size > (UINT64_C(4) << 30)) {
        h->disabled = true;
        return NULL;
    }
    if (hv_vm_create(NULL) != HV_SUCCESS) {
        h->disabled = true;
        return NULL;
    }
    h->eng = mmap(NULL, HVF_ENG_SIZE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    h->block_data = calloc((size_t)HVF_SETS * HVF_WAYS, sizeof(HVFBlockData));
    h->alloc_cap = 65536;
    h->alloc_order = calloc(h->alloc_cap, sizeof(HVFAllocEntry));
    if (h->eng == MAP_FAILED || !h->block_data || !h->alloc_order) {
        if (h->eng && h->eng != MAP_FAILED) munmap(h->eng, HVF_ENG_SIZE);
        free(h->block_data); free(h->alloc_order);
        hv_vm_destroy();
        h->eng = NULL; h->block_data = NULL; h->alloc_order = NULL;
        h->disabled = true;
        return NULL;
    }
    if (hv_vm_map(h->eng, HVF_ENG_VA, HVF_ENG_SIZE,
                  HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC) != HV_SUCCESS ||
        hv_vm_map(mem->ram, 0, mem->size, HV_MEMORY_READ | HV_MEMORY_WRITE) != HV_SUCCESS ||
        hv_vcpu_create(&h->vcpu, &h->exit, NULL) != HV_SUCCESS) {
        hv_vm_destroy();
        munmap(h->eng, HVF_ENG_SIZE);
        free(h->block_data); free(h->alloc_order);
        h->eng = NULL; h->block_data = NULL; h->alloc_order = NULL;
        h->disabled = true;
        return NULL;
    }
    h->guest_ram = mem->ram;
    h->guest_size = mem->size;
    h->ram_mapped = true;
    h->code = (uint32_t *)(h->eng + HVF_O_CODE);
    for (unsigned s = 0; s < HVF_SETS; s++)
        for (unsigned w = 0; w < HVF_WAYS; w++)
            h->blocks[s][w].data = &h->block_data[(size_t)s * HVF_WAYS + w];
    for (unsigned i = 0; i < HVF_SLOTS; i++) {
        h->slots[i].l1 = (FastL1JC *)(h->eng + HVF_O_L1JC + (size_t)i * HVF_L1JC_STRIDE);
        h->slots[i].l2 = (FastL2JC *)(h->eng + HVF_O_L2JC + (size_t)i * HVF_L2JC_STRIDE);
        l1_jc_init(h->slots[i].l1);
        l2_jc_init(h->slots[i].l2);
        uint64_t *l1 = hvf_slot_l1(h, i);
        for (unsigned g = 0; g < 4; g++)
            l1[g] = hvf_eng_ipa(h, hvf_slot_l2(h, i, g)) | 3u;
        l1[4] = l1[0]; // 4..5 GiB alias for 32-bit wrap
        // Engine 1 GiB global block at VA 8 GiB: UXN=1, PXN=0, AF=1, SH=IS, Attr0=Normal WB, nG=0
        l1[8] = HVF_ENG_VA | (UINT64_C(1) << 54) | (1u << 10) | (3u << 8) | 1u;
    }
    // EL1 exception vectors: brk #(16+v) (Data Abort EL1h = v=4 -> brk #20)
    uint32_t *vec = (uint32_t *)(h->eng + HVF_O_VEC);
    for (unsigned v = 0; v < 16; v++)
        vec[v * 32] = 0xd4200000u | ((16u + v) << 5);
    // TLBI stubs
    uint32_t *tl = (uint32_t *)(h->eng + HVF_O_TLBI);
    // +0x00: vmalle1is
    tl[0] = 0xd5033a9fu; tl[1] = 0xd508831fu; tl[2] = 0xd5033b9fu; tl[3] = 0xd5033fdfu; tl[4] = 0xd4200020u;
    // +0x40: vae1is, x0
    tl[16] = 0xd5033a9fu; tl[17] = 0xd5088320u; tl[18] = 0xd5033b9fu; tl[19] = 0xd5033fdfu; tl[20] = 0xd4200020u;
    // +0x80: aside1is, x0
    tl[32] = 0xd5033a9fu; tl[33] = 0xd5088340u; tl[34] = 0xd5033b9fu; tl[35] = 0xd5033fdfu; tl[36] = 0xd4200020u;
    sys_icache_invalidate(h->eng + HVF_O_VEC, 8192);

    hvf_init_trampolines(h);

    uint64_t mmfr0 = 0, sctlr = 0;
    hv_vcpu_get_sys_reg(h->vcpu, HV_SYS_REG_ID_AA64MMFR0_EL1, &mmfr0);
    h->as16 = ((mmfr0 >> 4) & 15u) == 2;
    h->asid_next = 2;
    h->asid_last = h->as16 ? 65533u : 253u;

    hv_vcpu_set_trap_debug_exceptions(h->vcpu, true);
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_MAIR_EL1, 0xffu);
    // 4 KiB granule (TG0=0), 36-bit VA (T0SZ=28), Inner/Outer WBWA, IS, EPD1=1, IPS=40-bit (2), 16-bit ASID
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_TCR_EL1,
                        28u | (1u << 8) | (1u << 10) | (3u << 12) | (1u << 23) | (UINT64_C(2) << 32) |
                        ((uint64_t)h->as16 << 36));
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_TTBR0_EL1,
                        hvf_eng_ipa(h, hvf_slot_l1(h, 0)) | (UINT64_C(1) << 48));
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_VBAR_EL1, HVF_ENG_VA + HVF_O_VEC);
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_CPACR_EL1, 3u << 20); // Enable FP/NEON at EL1
    hv_vcpu_set_reg(h->vcpu, HV_REG_FPCR, 0);
    hv_vcpu_set_reg(h->vcpu, HV_REG_X19, HVF_ENG_VA + HVF_O_SYS);
    hv_vcpu_set_reg(h->vcpu, HV_REG_X20, HVF_ENG_VA + HVF_O_SLICE);
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_SP_EL1, HVF_ENG_VA + HVF_O_SLICE + 4080u);
    hv_vcpu_get_sys_reg(h->vcpu, HV_SYS_REG_SCTLR_EL1, &sctlr);
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_SCTLR_EL1, sctlr | 1u | (1u << 2) | (1u << 12)); // M | C | I

    h->last_abort_pc = UINT64_MAX;
    h->vm_ok = true;
    return h;
}

static void x86_hvf_destroy(X86HVF *h)
{
    if (!h) return;
    if (h->vm_ok) {
        hv_vcpu_destroy(h->vcpu);
        hv_vm_destroy();
    }
    if (h->eng && h->eng != MAP_FAILED) munmap(h->eng, HVF_ENG_SIZE);
    free(h->block_data);
    free(h->alloc_order);
    free(h);
}

static inline bool hvf_is_x87_trans(uint64_t imm)
{
    unsigned op = (unsigned)(imm >> 8), m = (unsigned)(imm & 255);
    return op == 0xd9 && (m == 0xf0 || m == 0xf1 || m == 0xf3 || m == 0xf9 || m >= 0xfc);
}

static bool hvf_exec_x87_trans(X86System *s, unsigned imm)
{
    if (!s->fpu_initialized || (s->cr0 & 12) || (s->fcw & 0x3f) != 0x3f) return false;
    unsigned m = imm & 255u;
    unsigned top = (s->fsw >> 11) & 7u, next = (top + 1u) & 7u;
    uint8_t mask = s->ftw & s->st_fp64_mask;
    if (!(mask & (1u << top))) return false;
    double value = s->st_fp64[top];
    if (!isfinite(value)) return false;
    bool pop = (m == 0xf1 || m == 0xf9 || m == 0xf3);
    if (m == 0xfc) {
        switch ((s->fcw >> 10) & 3u) {
        case 0: value = nearbyint(value); break;
        case 1: value = floor(value); break;
        case 2: value = ceil(value); break;
        default: value = trunc(value); break;
        }
    } else if (m >= 0xfe) {
        if (fabs(value) >= 0x1p63) { s->fsw |= 0x400; return true; }
        s->fsw &= (uint16_t)~0x400;
        value = (m == 0xfe) ? sin(value) : cos(value);
    } else if (m == 0xf0) {
        value = expm1(value * 0x1.62e42fefa39efp-1);
    } else {
        if (!(mask & (1u << next))) return false;
        double y = s->st_fp64[next];
        if (!isfinite(y)) return false;
        if (m == 0xfd) {
            if (!(y >= -32768.0 && y <= 32767.0)) return false;
            value = ldexp(value, (int)y);
        } else if (m == 0xf3) {
            value = atan2(y, value);
        } else {
            if (m == 0xf1 && !(value > 0.0)) return false;
            if (m == 0xf9 && !(value > -1.0)) return false;
            value = y * (m == 0xf1 ? log2(value) : log1p(value) * 0x1.71547652b82fep0);
        }
    }
    if (!isfinite(value)) return false;
    if (pop) {
        s->ftw &= (uint8_t)~(1u << top);
        s->st_fp64_mask &= (uint8_t)~(1u << top);
        top = next;
        s->fsw = (uint16_t)((s->fsw & ~0x3800u) | (top << 11));
    }
    s->st_fp64[top] = value;
    s->st_fp64_mask |= (uint8_t)(1u << top);
    return true;
}

static inline bool hvf_can_emit_ins(const Ins *i, bool fast_x87)
{
    Kind k = i->kind;
    if (k >= COPY) return false;
    if (k == PORT_IO || k == SOFTWARE_INT || k == FP_HELPER || (k == FX_MEMORY && !is_mxcsr_op(i)) ||
        k == MSR || k == CPU_ID || k == MONITOR_WAIT || k == INVALIDATE_CACHE ||
        k == CONTROL_WRITE || k == CONTROL_READ || k == SWAP_GS || k == ENABLE_IRQ ||
        k == CLTS || k == SEG_LOAD || k == TABLE_LOAD ||
        k == SYSCALL64 || k == SYSRET64 ||
        k == SYSENTER32 || k == SYSEXIT32 || k == IRET64 || k == FAR_RETURN ||
        k == DIV_WIDE || k == CMP_PAIR || k == POPFLAGS)
        return false;
    if (k == BIT && i->store) return false;
    if ((k == MUL_PAIR || k == IMUL_PAIR) && i->width < 4) return false;
    if (k == PUSH_MEMORY && i->width != 4) return false;
    if (k == INDIRECT && i->call && i->width != 4) return false;
    if (k == X87_OP && i->imm != 0xdfe0 && i->imm != 0x9b && !is_x87_cw(i) &&
        !(fast_x87 && (i->imm == 0xd9fa || i->imm == 0xd9f8 || hvf_is_x87_trans(i->imm))))
        return false;
    if (k == X87_REG && !fast_x87) return false;
    if (k == X87_TRANSFER && !fast_x87) return false;
    if (k == X87_ARITH && !fast_x87) return false;
    return true;
}

static inline const HVFAllocEntry *hvf_lookup_abort_block(const X86HVF *h, uint32_t word_off)
{
    unsigned lo = 0, hi = h->alloc_count;
    while (lo < hi) {
        unsigned mid = lo + ((hi - lo) >> 1);
        const HVFAllocEntry *ae = &h->alloc_order[mid];
        if (word_off < ae->start_word) hi = mid;
        else if (word_off >= ae->end_word) lo = mid + 1;
        else return ae;
    }
    return NULL;
}

static inline void hvf_patch_pending(X86HVF *h, uint32_t vtag, uint64_t pc, uint32_t target_word)
{
    unsigned s = (unsigned)((pc ^ (pc >> LINK_SET_BITS)) & LINK_MASK);
    PendingLink *row = h->links[s];
    for (unsigned k = 0; k < LINK_WAYS; k++) {
        if (row[k].valid_tag == vtag && row[k].target_pc == pc) {
            uint32_t pw = row[k].patch_word;
            int32_t delta = (int32_t)target_word - (int32_t)pw;
            h->code[pw] = 0x14000000u | ((uint32_t)delta & 0x3ffffffu);
            sys_icache_invalidate(h->code + pw, 4);
            row[k].valid_tag = 0;
        }
    }
}

static inline void hvf_record_pending(X86HVF *h, uint32_t vtag, uint64_t target_pc, uint32_t patch_word)
{
    unsigned s = (unsigned)((target_pc ^ (target_pc >> LINK_SET_BITS)) & LINK_MASK);
    PendingLink *row = h->links[s];
    for (unsigned k = 0; k < LINK_WAYS; k++) {
        if (row[k].valid_tag != vtag) {
            row[k] = (PendingLink){ .target_pc = target_pc, .patch_word = patch_word, .valid_tag = vtag };
            return;
        }
    }
    row[patch_word & (LINK_WAYS - 1)] = (PendingLink){ .target_pc = target_pc, .patch_word = patch_word, .valid_tag = vtag };
}

// Returns 0=new leaf, 1=replaced existing leaf (needs TLBI), 2=flushed L3 pool (TTBR0 changed).
static int hvf_map_page(X86HVF *h, HVFSlot *sl, uint32_t va, uint64_t pa, bool writable)
{
    unsigned si = (unsigned)(sl - h->slots);
    unsigned g = va >> 30;
    unsigned l2_idx = (va >> 21) & 511u;
    unsigned l3_idx = (va >> 12) & 511u;
    uint64_t *l2 = hvf_slot_l2(h, si, g);
    uint64_t d2 = l2[l2_idx];
    uint64_t *l3;
    int status = 0;
    if (!(d2 & 1u)) {
        if (h->l3_used >= HVF_L3_POOL_PAGES) {
            hvf_flush_all_pt_now(h);
            d2 = l2[l2_idx];
            status = 2;
        }
        l3 = (uint64_t *)(h->eng + HVF_O_L3_POOL + (size_t)(h->l3_used++) * 4096u);
        memset(l3, 0, 4096);
        l2[l2_idx] = hvf_eng_ipa(h, l3) | 3u;
    } else {
        l3 = (uint64_t *)(h->eng + ((d2 & UINT64_C(0xfffffffff000)) - HVF_ENG_VA));
    }
    // 4 KiB L3 leaf: UXN|PXN (3<<53), nG (1<<11), AF (1<<10), SH_IS (3<<8), AP (0=RW, 0x80=RO), VALID_L3 (3)
    uint64_t old_leaf = l3[l3_idx];
    uint64_t leaf = (pa & ~UINT64_C(4095)) | (UINT64_C(3) << 53) | (UINT64_C(1) << 11) | (writable ? 0x703u : 0x783u);
    l3[l3_idx] = leaf;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if (status == 2) return 2;
    return (old_leaf & 1u) ? 1 : 0;
}

#endif // PT_X86_HVF
