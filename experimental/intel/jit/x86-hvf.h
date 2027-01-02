// SPDX-License-Identifier: GPL-2.0-or-later
// Apple Silicon Hypervisor.framework (HVF) Stage-2 + EL1 4 KiB shadow MMU
// execution engine for 32-bit compat and 64-bit user mode (user && paging).
// Included by x86-dbt.c when PT_X86_HVF is defined.
#pragma once
#ifdef PT_X86_HVF
#include <Hypervisor/Hypervisor.h>
#include <math.h>
#include <mach/mach_time.h>

enum {
    HVF_SLOTS         = 32,
    HVF_SETS          = 65536,
    HVF_WAYS          = 4,
    HVF_EDGES         = 4,
    HVF_PT_POOL_PAGES = 8192,               // 32 MiB of 4 KiB L1/L2/L3 tables
    HVF_ARENA_WORDS   = 32 << 20,           // 128 MiB HVF code arena (100% within ±32M B range)
    HVF_L1JC_STRIDE   = 135168u,            // 33 * 4 KiB (>= sizeof(FastL1JC))
    HVF_L2JC_STRIDE   = 561152u,            // 137 * 4 KiB (>= sizeof(FastL2JC))

    HVF_O_VEC         = 0x0000000u,         // 4 KiB EL1 exception vectors
    HVF_O_TLBI        = 0x0001000u,         // 4 KiB TLBI stubs (vmalle1is, vae1is, aside1is)
    HVF_O_SYS         = 0x0002000u,         // 4 KiB X86System shadow
    HVF_O_SLICE       = 0x0003000u,         // 4 KiB Slice shadow
    HVF_O_TTBR1       = 0x0004000u,         // 4 KiB shared TTBR1_EL1 L1 table (T1SZ=28, engine at l1[8])
    HVF_O_PT_ROOTS    = 0x0005000u,         // 32 * 4 KiB = 128 KiB (48-bit L0 root per slot)
    HVF_O_L1JC        = 0x0030000u,         // 32 * HVF_L1JC_STRIDE = 0x420000
    HVF_O_L2JC        = 0x0450000u,         // 32 * HVF_L2JC_STRIDE = 0x1120000
    HVF_O_PT_POOL     = 0x1570000u,         // 8192 * 4 KiB = 32 MiB (0x2000000)
    HVF_O_CODE        = 0x3570000u,         // 128 MiB ARM64 code arena (0x8000000)
    HVF_ENG_SIZE      = HVF_O_CODE + (HVF_ARENA_WORDS * 4u)
};

#define HVF_ENG_IPA_BASE (UINT64_C(8) << 30)                // 8 GiB IPA base for engine mappings
#define HVF_ENG_VA       UINT64_C(0xfffffff200000000)       // TTBR1_EL1 (T1SZ=28, l1[8], 1 GiB global block)

_Static_assert(sizeof(X86System) <= 4096, "X86System exceeds HVF_O_SYS page");
// The upper half of the Slice page holds the SMP clock base for inline
// RDTSC (HVF_SLICE_CLOCK) below the small EL1 stack at its top.
enum { HVF_SLICE_CLOCK = 2048 };
_Static_assert(sizeof(Slice) <= HVF_SLICE_CLOCK, "Slice overlaps the HVF clock base");
_Static_assert(sizeof(FastL1JC) <= HVF_L1JC_STRIDE, "FastL1JC exceeds HVF_L1JC_STRIDE");
_Static_assert(sizeof(FastL2JC) <= HVF_L2JC_STRIDE, "FastL2JC exceeds HVF_L2JC_STRIDE");
_Static_assert(HVF_O_PT_ROOTS + HVF_SLOTS * 4096u <= HVF_O_L1JC, "HVF PT roots overlap L1JC");
_Static_assert(HVF_O_L1JC + HVF_SLOTS * HVF_L1JC_STRIDE <= HVF_O_L2JC, "HVF L1JC overlaps L2JC");
_Static_assert(HVF_O_L2JC + HVF_SLOTS * HVF_L2JC_STRIDE <= HVF_O_PT_POOL, "HVF L2JC overlaps PT pool");
_Static_assert((HVF_ENG_SIZE & 16383u) == 0, "HVF_ENG_SIZE must be 16 KiB aligned");
_Static_assert(HVF_ENG_SIZE <= (1u << 30), "HVF engine exceeds single 1 GiB L1 block");

typedef struct {
    uint32_t arena_word, tail_word;
    uint32_t entry_word; // the first word, while the block is closed
    uint32_t door;       // where its older copies jump to (hvf_door), or 0
    uint16_t arm_off[MAX_INS + 1];
    uint8_t offsets[MAX_INS];
    uint8_t bytes[MAX_BYTES];
    // The jumps that may lead straight into other blocks, to point them
    // elsewhere when the block is used again (hvf_rebind).
    uint8_t edge_count;
    struct {
        uint64_t target_pc;
        uint32_t slow; // the word that starts the lookup in place of the jump
        uint16_t pos;
        bool bare;     // emitted for a known target: there is no lookup
    } edges[HVF_EDGES];
} HVFBlockData;

typedef struct {
    uint64_t pc;
    uint32_t valid_gen;
    uint32_t flags;
    uint8_t len, count, heat;
    // Closed: a page it was translated from was written or unmapped, and its
    // first word leads to an exit. Shared: more than one live address space
    // may jump to it, so none of them can open it again for the others.
    bool closed, shared;
    bool simd_first; // starts with the vector instruction it is marked for
    bool daz; // compiled for denormals-are-zero; matters only with BF_SIMD
    // Compiled for SSE not rounding to nearest. Matters only with BF_LAZY,
    // here: the block has x87 arithmetic or a reciprocal estimate in it, or
    // ends before x87 arithmetic.
    bool directed;
    uint64_t entry_va;
    HVFBlockData *data;
} HVFBlock;

typedef struct {
    uint64_t pc;
    uint32_t start_word, end_word;
    uint8_t count;
    uint8_t offsets[MAX_INS];
    uint16_t arm_off[MAX_INS + 1];
} HVFAllocEntry;

// The blocks of a guest page, so that a write to it closes those and no
// others. A block whose only instruction crosses into the next page is in two
// lists. Numbers are one more than the index; zero ends a list.
typedef struct { uint32_t page, next, prev; } HVFPageLink;
enum { HVF_PAGES = (int)((UINT64_C(6) << 30) >> 12) };
#define HVF_PAGE_COARSE 0x80000000u // code from it runs that no list holds

typedef struct {
    bool valid, wide, pt_dirty, code_dirty;
    bool asid_dirty; // entries of the shadow tables went: the TLB may hold them
    bool jc_has_math;
    uint64_t cr3, cr0, cr4, efer, lru;
    uint32_t mxcsr_ctl, valid_tag;
    unsigned asid;
    FastL1JC *l1;
    FastL2JC *l2;
} HVFSlot;

// The kernel lends a thread the FPU at its first vector instruction. Until
// then blocks end before one: a loop with a vector instruction on a path it
// does not take would otherwise leave for the interpreter at every step.
static inline bool hvf_no_simd(const HVFSlot *sl)
{
    return (sl->cr0 & 12) || !(sl->cr4 & 512);
}

// MIN and MAX return an operand unchanged, or zero for a subnormal one with
// MXCSR.DAZ. That costs two more instructions, only spent on those programs.
static inline bool hvf_daz(const HVFSlot *sl)
{
    return (sl->mxcsr_ctl & 0x40) != 0;
}

static inline bool hvf_directed(const HVFSlot *sl)
{
    return (sl->mxcsr_ctl & 0x6000) != 0;
}

typedef struct X86HVF {
    hv_vcpu_t vcpu;
    hv_vcpu_exit_t *exit;
    uint8_t *eng;
    uint8_t *guest_ram;
    size_t guest_size;
    bool vm_ok, ram_mapped, as16, disabled;
    bool pt_dirty, code_dirty, arena_dirty;
    bool tso, tsc_inline, smp_ready;
    uint64_t local_hits, peer_hits, disk_hits;
    unsigned index;      // engine number inside the process-wide VM
    uint64_t ipa;        // where this engine sits in guest-physical space
    unsigned asid_first, asid_next, asid_last;
    // SMP: per guest page-table page, the slots whose shadow tables were
    // built through it (sticky), and the slots a peer vCPU has since
    // invalidated by writing to such a page.
    uint32_t *pt_mark;
    size_t pt_mark_cap;
    uint32_t ext_pfns[64];
    uint32_t ext_pfn_wr;
    uint64_t stub_x0;    // x0 as the last stub left it
    uint64_t vt_distance; // mach_absolute_time() - CNTVCT_EL0 the vCPU offset was set from
    uint32_t ext_slots;
    // Single entries of such pages that a peer is changing (under ext_lock).
    struct { uint64_t old; uint32_t pfn, off; } ext_entries[32];
    os_unfair_lock ext_lock;
    uint32_t ext_entry_n;
    struct UnsettledEntry *unsettled; // this vCPU's own (peer_store_landed)
    unsigned unsettled_n;
    // Where each page is mapped writable: generation, MANY, slot and page
    // number. Of the present generation only when it may be mapped at all.
    uint64_t *rw_home;
    uint32_t rw_gen;
    uint64_t stats_narrow[4]; // one mapping: revoked, could not be; peer entry: followed, whole space
    uint64_t stats_ext_flushes, stats_quiesce, stats_quiesce_timeouts;
    // Why the path handed control back: no translation for the next block
    // (by its first two opcode bytes), slice budget, FP state.
    uint64_t stats_stop_budget, stats_stop_state, stats_stop_untranslated;
    // log2 histograms: slice limit on entry, and limit at a budget stop.
    uint64_t limit_hist[32], budget_hist[32], budget_zero_ran;
    // Refused writes: own code or page table, peer code, peer page table, monitored.
    uint64_t stats_refused[4];
    struct { uint32_t vpn, n; } refused_top[64];
    uint32_t stop_hist[65536];
    unsigned pt_pool_used;
    uint32_t tramp[TRAMP_COUNT];
    uint32_t *code;
    uint32_t code_used, tramp_words;
    uint32_t tail_low; // the exits of all blocks grow down from the arena's end
    uint64_t slot_clock, last_ttbr, last_x15;
    uint32_t last_fpcr;
    uint64_t last_abort_pc, last_abort_cr3;
    uint32_t slot_tag_gen;
    HVFSlot slots[HVF_SLOTS];
    HVFBlock blocks[HVF_SETS][HVF_WAYS];
    HVFBlockData *block_data;
    uint32_t *page_head;
    HVFPageLink *page_links;
    uint32_t *page_base; // for a guest page table: the 2 MB it maps, plus one
    bool page_lists;
    uint64_t stats_page[8]; // writes, coarse writes, closed, opened, replaced, made coarse, recompiled, single mappings dropped
    HVFAllocEntry *alloc_order;
    unsigned alloc_count, alloc_cap;
    // Code written since the guest last ran, to be made visible in one go.
    struct { uint32_t at, words; } fresh[64];
    unsigned fresh_count;
    uint64_t stats_ahead, stats_marks_shared;
    PendingLink links[LINK_SETS][LINK_WAYS];
    uint64_t stats_entries, stats_steps, stats_faults_filled, stats_faults_exit, stats_flushes;
} X86HVF;

#include "x86-hvf-cache.h"

static inline uint64_t *hvf_slot_l0(X86HVF *h, unsigned s)
{
    return (uint64_t *)(h->eng + HVF_O_PT_ROOTS + (size_t)s * 4096u);
}

// The engine is at the same guest-virtual address on every vCPU. Its
// guest-physical address differs, because all vCPUs share one VM.
static inline uint64_t hvf_eng_ipa(const X86HVF *h, const void *p)
{
    return h->ipa + (uint64_t)((const uint8_t *)p - h->eng);
}

static inline uint64_t hvf_eng_va(const X86HVF *h, const void *p)
{
    return HVF_ENG_VA + (uint64_t)((const uint8_t *)p - h->eng);
}

enum { HVF_VRAM_MAX_GRANULES = (256u << 20) / 16384u };
static struct {
    os_unfair_lock lock;
    unsigned refs, used;
    uint8_t *ram;
    size_t size;
    // Guarded direct VRAM region mapped into Stage-2 inside the PCI hole.
    uint8_t *vram_host;
    uint64_t vram_ipa;
    size_t vram_size;
    bool vram_mapped;
    uint8_t vram_prot[HVF_VRAM_MAX_GRANULES];
    int (*vram_fault)(void *, uint64_t, uint64_t, int, uint64_t, uint32_t);
    void *vram_fault_dev;
    void (*vram_note_write)(void *, uint64_t, uint64_t);
    void *vram_note_ctx;
} hvf_vm = { .lock = OS_UNFAIR_LOCK_INIT };
static _Atomic uint64_t hvf_vram_ipa_fast;
static _Atomic size_t hvf_vram_size_fast;
enum { HVF_MAX_ENGINES = 4 };

static inline hv_memory_flags_t hvf_vram_hv_flags(unsigned prot)
{
    return (prot & 1u ? HV_MEMORY_READ : 0) | (prot & 2u ? HV_MEMORY_WRITE : 0);
}

static bool hvf_map_guest_ram(uint8_t *ram, size_t size)
{
    if (size <= X86_DEVICE_BASE)
        return hv_vm_map(ram, 0, size, HV_MEMORY_READ | HV_MEMORY_WRITE) == HV_SUCCESS;
    if (hv_vm_map(ram, 0, X86_DEVICE_BASE, HV_MEMORY_READ | HV_MEMORY_WRITE) != HV_SUCCESS)
        return false;
    if (size > X86_DEVICE_END &&
        hv_vm_map(ram + X86_DEVICE_END, X86_DEVICE_END, size - X86_DEVICE_END,
                  HV_MEMORY_READ | HV_MEMORY_WRITE) != HV_SUCCESS) {
        hv_vm_unmap(0, X86_DEVICE_BASE);
        return false;
    }
    return true;
}

static void hvf_unmap_guest_ram(size_t size)
{
    if (size <= X86_DEVICE_BASE) {
        hv_vm_unmap(0, size);
    } else {
        hv_vm_unmap(0, X86_DEVICE_BASE);
        if (size > X86_DEVICE_END) hv_vm_unmap(X86_DEVICE_END, size - X86_DEVICE_END);
    }
}

static inline bool hvf_vram_contains(uint64_t pa)
{
    size_t sz = atomic_load_explicit(&hvf_vram_size_fast, memory_order_acquire);
    if (!sz) return false;
    uint64_t base = atomic_load_explicit(&hvf_vram_ipa_fast, memory_order_relaxed);
    return pa >= base && pa - base < sz;
}

void x86_hvf_vram_map(uint8_t *host, uint64_t ipa, size_t size)
{
    os_unfair_lock_lock(&hvf_vm.lock);
    if (hvf_vm.vram_mapped) {
        atomic_store_explicit(&hvf_vram_size_fast, 0, memory_order_release);
        hv_vm_unmap(hvf_vm.vram_ipa, hvf_vm.vram_size);
        hvf_vm.vram_mapped = false;
    }
    hvf_vm.vram_host = NULL;
    hvf_vm.vram_ipa = 0;
    hvf_vm.vram_size = 0;
    memset(hvf_vm.vram_prot, 0, sizeof hvf_vm.vram_prot);
    if (host && size && size <= (256u << 20) && !((uintptr_t)host & 16383u) && !(ipa & 16383u) && !(size & 16383u) &&
        ipa >= X86_DEVICE_BASE && ipa + size <= X86_DEVICE_END) {
        hvf_vm.vram_host = host;
        hvf_vm.vram_ipa = ipa;
        hvf_vm.vram_size = size;
        if (hvf_vm.refs > 0 && hv_vm_map(host, ipa, size, 0) == HV_SUCCESS) {
            hvf_vm.vram_mapped = true;
            atomic_store_explicit(&hvf_vram_ipa_fast, ipa, memory_order_relaxed);
            atomic_store_explicit(&hvf_vram_size_fast, size, memory_order_release);
        }
    }
    os_unfair_lock_unlock(&hvf_vm.lock);
}

int x86_hvf_vram_protect(uint64_t off, uint64_t n, unsigned prot)
{
    int rc = -1;
    os_unfair_lock_lock(&hvf_vm.lock);
    if (hvf_vm.vram_host && off <= hvf_vm.vram_size && n <= hvf_vm.vram_size - off &&
        !(off & 16383u) && !(n & 16383u)) {
        size_t first = (size_t)(off >> 14), count = (size_t)(n >> 14);
        if (!hvf_vm.vram_mapped ||
            hv_vm_protect(hvf_vm.vram_ipa + off, n, hvf_vram_hv_flags(prot)) == HV_SUCCESS) {
            for (size_t i = 0; i < count; i++) hvf_vm.vram_prot[first + i] = (uint8_t)prot;
            rc = 0;
        }
    }
    os_unfair_lock_unlock(&hvf_vm.lock);
    return rc;
}

void x86_hvf_vram_guard(int (*fault)(void *, uint64_t, uint64_t, int, uint64_t, uint32_t), void *device,
                        void (*note_write)(void *, uint64_t, uint64_t), void *note_ctx)
{
    os_unfair_lock_lock(&hvf_vm.lock);
    hvf_vm.vram_fault = fault;
    hvf_vm.vram_fault_dev = device;
    hvf_vm.vram_note_write = note_write;
    hvf_vm.vram_note_ctx = note_ctx;
    os_unfair_lock_unlock(&hvf_vm.lock);
}

static inline bool hvf_vram_handle_fault(uint64_t ipa, bool write)
{
    os_unfair_lock_lock(&hvf_vm.lock);
    bool ours = hvf_vm.vram_mapped && hvf_vm.vram_fault &&
                ipa >= hvf_vm.vram_ipa && ipa - hvf_vm.vram_ipa < hvf_vm.vram_size;
    int (*fault)(void *, uint64_t, uint64_t, int, uint64_t, uint32_t) = ours ? hvf_vm.vram_fault : NULL;
    void *dev = ours ? hvf_vm.vram_fault_dev : NULL;
    uint64_t off = ours ? ipa - hvf_vm.vram_ipa : 0;
    void (*note)(void *, uint64_t, uint64_t) = ours ? hvf_vm.vram_note_write : NULL;
    void *note_ctx = ours ? hvf_vm.vram_note_ctx : NULL;
    os_unfair_lock_unlock(&hvf_vm.lock);
    if (!fault) return false;
    int r = fault(dev, off, 0, write ? 1 : 0, 0, 0);
    if (r > 0 && write && note) note(note_ctx, off & ~UINT64_C(16383), 16384u);
    return r > 0;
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
    hv_vcpu_get_reg(h->vcpu, HV_REG_X0, &h->stub_x0);
    hv_vcpu_set_reg(h->vcpu, HV_REG_X0, saved_x0);
}

// One pass of the stub has been seen to leave an entry behind (about 5% of
// runs of the CR3 switch test). Two passes did not in 300 runs. ASIDs are
// also never handed out again before the counter wraps, so a survivor of
// this flush cannot be matched by a new address space.
static inline void hvf_tlbi_all(X86HVF *h)
{
    hvf_run_tlbi_stub(h, 0x00, 0);
    hvf_run_tlbi_stub(h, 0x00, 0);
}

static inline void hvf_tlbi_va(X86HVF *h, unsigned asid, uint64_t va, bool wide)
{
    uint64_t op = ((uint64_t)asid << 48) | ((va >> 12) & UINT64_C(0xfffffffffff));
    hvf_run_tlbi_stub(h, 0x40, op);
    if (!wide && va < (UINT64_C(1) << 30)) {
        uint64_t alias = ((uint64_t)asid << 48) | (((va + (UINT64_C(4) << 30)) >> 12) & UINT64_C(0xfffffffffff));
        hvf_run_tlbi_stub(h, 0x40, alias);
    }
}

static inline unsigned hvf_alloc_asid(X86HVF *h)
{
    if (h->asid_next > h->asid_last) {
        hvf_tlbi_all(h);
        h->asid_next = h->asid_first;
        for (unsigned i = 0; i < HVF_SLOTS; i++) {
            if (h->slots[i].valid) h->slots[i].asid = h->asid_next++;
        }
    }
    return h->asid_next++;
}

enum { HVF_RW_SHIFT = 41, HVF_RW_GENS = 1 << 23 };
#define HVF_RW_MANY (UINT64_C(1) << 40)

static inline void hvf_slot_clear_pt(X86HVF *h, HVFSlot *sl)
{
    unsigned si = (unsigned)(sl - h->slots);
    memset(hvf_slot_l0(h, si), 0, 4096u);
    sl->asid = hvf_alloc_asid(h);
    sl->pt_dirty = sl->asid_dirty = false;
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
    memset(hvf_slot_l0(h, 0), 0, (size_t)HVF_SLOTS * 4096u);
    for (unsigned i = 0; i < HVF_SLOTS; i++)
        h->slots[i].pt_dirty = h->slots[i].asid_dirty = false;
    h->pt_pool_used = 0;
    if (++h->rw_gen >= HVF_RW_GENS) {
        if (h->rw_home) memset(h->rw_home, 0, HVF_PAGES * sizeof *h->rw_home);
        h->rw_gen = 1;
    }
    hvf_tlbi_all(h);
    for (unsigned i = 0; i < HVF_SLOTS; i++) {
        if (h->slots[i].valid) h->slots[i].asid = hvf_alloc_asid(h);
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
    if (h->page_head) memset(h->page_head, 0, HVF_PAGES * sizeof *h->page_head);
    if (h->page_links) memset(h->page_links, 0, (size_t)HVF_SETS * HVF_WAYS * 2 * sizeof *h->page_links);
    for (unsigned s = 0; s < HVF_SETS; s++)
        for (unsigned w = 0; w < HVF_WAYS; w++) {
            HVFBlockData *d = h->blocks[s][w].data;
            h->blocks[s][w] = (HVFBlock){ .data = d };
        }
    memset(h->links, 0, sizeof h->links);
    h->code_used = h->tramp_words;
    h->tail_low = HVF_ARENA_WORDS;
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

// Remember where the last table of a walk maps to, so that a write to one of
// its entries is a write about one page. Returns true when the table was seen
// at another place: what was mapped through it there has to go first.
static inline bool hvf_note_table(X86HVF *h, const X86Path *path, uint64_t va)
{
    if (!h->page_base || path->count != 4) return false;
    uint64_t pfn = path->slots[3] >> 12;
    if (pfn >= HVF_PAGES) return false;
    uint32_t base = (uint32_t)(va >> 21) + 1u, old = h->page_base[pfn];
    h->page_base[pfn] = base;
    return old && old != base;
}

// The shadow entry for a page of slot i, or NULL when no table leads there.
static inline PT_NO_SIMD uint64_t *hvf_leaf(X86HVF *h, unsigned i, uint64_t va)
{
    uint64_t *table = hvf_slot_l0(h, i);
    for (int shift = 39; table && shift > 12; shift -= 9) {
        uint64_t d = table[(va >> shift) & 511u];
        table = d & 1u ? (uint64_t *)(h->eng + ((d & UINT64_C(0xfffffffff000)) - h->ipa)) : NULL;
    }
    return table ? table + ((va >> 12) & 511u) : NULL;
}

// One page left an address space or changed: forget its shadow entry. A new
// ASID stands in for the TLB invalidation, which would take a trip through
// the guest; the other entries are only read again by the hardware.
static inline PT_NO_SIMD void hvf_drop_leaf(X86HVF *h, unsigned i, uint64_t va)
{
    HVFSlot *sl = &h->slots[i];
    if (!sl->valid || sl->pt_dirty) return;
    uint64_t *leaf = hvf_leaf(h, i, va);
    if (!leaf || !(*leaf & 1u)) return;
    *leaf = 0;
    sl->asid_dirty = true;
}

static inline PT_NO_SIMD void hvf_drop_page(X86HVF *h, uint64_t cr3, uint64_t va)
{
    h->stats_page[7]++;
    for (unsigned i = 0; i < HVF_SLOTS; i++)
        if (h->slots[i].valid && h->slots[i].cr3 == cr3) hvf_drop_leaf(h, i, va);
}

static inline PT_NO_SIMD bool hvf_maps_writable(X86HVF *h, uint64_t home, uint64_t pfn)
{
    unsigned i = (unsigned)(home >> 35) & 31u;
    uint64_t *leaf = hvf_leaf(h, i, (home & ((UINT64_C(1) << 35) - 1u)) << 12);
    return leaf && (*leaf & 0x81u) == 1u && ((*leaf & UINT64_C(0xfffffffff000)) >> 12) == pfn;
}

// Page pfn is now mapped writable at va in slot i.
static inline void hvf_note_writable(X86HVF *h, unsigned i, uint64_t va, uint64_t pfn)
{
    if (!h->rw_home || pfn >= HVF_PAGES) return;
    uint64_t gen = (uint64_t)h->rw_gen << HVF_RW_SHIFT, old = h->rw_home[pfn];
    uint64_t home = gen | ((uint64_t)i << 35) | ((va >> 12) & ((UINT64_C(1) << 35) - 1u));
    if (old == home) return;
    if ((old >> HVF_RW_SHIFT) == h->rw_gen) {
        if (old & HVF_RW_MANY) return;
        if (hvf_maps_writable(h, old, pfn)) home = gen | HVF_RW_MANY;
    }
    h->rw_home[pfn] = home;
}

// Take write access to page pfn away from every address space. Returns false
// when it is mapped in more places than one: then all mappings have to go.
static inline PT_NO_SIMD bool hvf_revoke_writable(X86HVF *h, uint64_t pfn)
{
    if (!h || h->pt_dirty) return true;
    if (!h->rw_home || pfn >= HVF_PAGES) return false;
    uint64_t home = h->rw_home[pfn];
    if ((home >> HVF_RW_SHIFT) != h->rw_gen) { h->stats_narrow[0]++; return true; }
    if (home & HVF_RW_MANY) { h->stats_narrow[1]++; return false; }
    if (hvf_maps_writable(h, home, pfn))
        hvf_drop_leaf(h, (unsigned)(home >> 35) & 31u, (home & ((UINT64_C(1) << 35) - 1u)) << 12);
    h->rw_home[pfn] = 0;
    h->stats_narrow[0]++;
    return true;
}

// Before slot sl runs (again): carry out what was asked for since.
static inline void hvf_settle(X86HVF *h, HVFSlot *sl)
{
    if (h->pt_dirty) hvf_flush_all_pt_now(h);
    else if (sl->asid_dirty) {
        sl->asid = hvf_alloc_asid(h);
        sl->asid_dirty = false;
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
    word(&e, 0xd2800012u); // movz x18,#0 (fl_op=0)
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
    word(&e, 0xa9053a8du); // stp x13,x14,[x20,#80] (fl_a, fl_b)
    word(&e, 0xa9064a9du); // stp x29,x18,[x20,#96] (fl_res, fl_op)
    transfer(&e, true, 12, 20, offsetof(Slice, remaining), 8);
    transfer(&e, true, 0, 20, offsetof(Slice, exit_reason), 4);
    word(&e, 0xd4200000u); // brk #0 (clean exit to host!)

    // TRAMP_FLAGS: pure ARM64 register-resident lazy flag materializer!
    // Inputs in registers: x13=fl_a, x14=fl_b, x29=fl_res, x18=fl_op.
    h->tramp[TRAMP_FLAGS] = e.len;
    word(&e, 0x2a1203f1u); // mov w17,w18
    word(&e, 0xd2800012u); // movz x18,#0 (fl_op=0)
    transfer(&e, false, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0x71003a3fu); // cmp w17,#14
    unsigned br_not_sub32 = e.len;
    word(&e, 0x54000001u); // b.ne not_sub32
    mov(&e, 10, 13);
    mov(&e, 11, 14);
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
    mov(&e, 10, 13);
    mov(&e, 11, 14);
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
    word(&e, 0x2a1d03f1u); // mov w17,w29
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
    mov(&e, 10, 29);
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
    word(&e, 0x2a1d03eau); // mov w10,w29
    word(&e, 0x7100015fu);
    word(&e, 0x1a9f17eau);
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57ebu);
    word(&e, 0xaa0b1d29u);
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u);
    e.words[br_arith32] |= (e.len - br_arith32) << 5;
    mov(&e, 10, 13);
    mov(&e, 11, 14);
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
    mov(&e, 10, 29);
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
    mov(&e, 10, 13);
    mov(&e, 17, 14);
    word(&e, 0x9acb214au);
    word(&e, 0x9acb2231u);
    word(&e, 0xab11014au);
    word(&e, 0x1a9f37eau);
    unsigned br_fin = e.len;
    word(&e, 0x14000000u);
    e.words[br_sub] |= (e.len - br_sub) << 5;
    mov(&e, 10, 13);
    mov(&e, 17, 14);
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
    mov(&e, 10, 13);
    mov(&e, 11, 14);
    mov(&e, 17, 29);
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
    mov(&e, 10, 29);
    word(&e, 0x9acb214au);
    word(&e, 0xf100015fu);
    word(&e, 0x1a9f17eau);
    word(&e, 0xaa0a1929u);
    word(&e, 0x1a9f57f1u);
    word(&e, 0xaa111d29u);
    mov(&e, 10, 13);
    mov(&e, 17, 14);
    word(&e, 0x9ad12551u);
    word(&e, 0x92400231u);
    word(&e, 0xaa110129u);
    mov(&e, 17, 29);
    word(&e, 0xca11014au);
    word(&e, 0x9acb214au);
    word(&e, 0xd37ffd4au);
    word(&e, 0xaa0a2d29u);
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xd65f03c0u);

    // TRAMP_CF: materialize ONLY CF from register-resident lazy flags into
    // [x19, #rflags] bit 0, preserving x13/x14/x29/x18 so subsequent memory
    // faults in INC/DEC [mem] still flush exact prior flags.
    h->tramp[TRAMP_CF] = e.len;
    word(&e, 0x53027e51u); // lsr w17,w18,#2 (cls)
    word(&e, 0x5100122au); // sub w10,w17,#4
    word(&e, 0x7100055fu); // cmp w10,#1
    unsigned cf_ret = e.len;
    word(&e, 0x54000009u); // b.ls ret_done (INC/DEC: CF already in rflags)
    word(&e, 0x7100063fu); // cmp w17,#1
    unsigned cf_zero = e.len;
    word(&e, 0x54000000u); // b.eq zero (LOGIC: CF=0)
    word(&e, 0x7100223fu); // cmp w17,#8
    unsigned cf_shift = e.len;
    word(&e, 0x54000000u); // b.eq shift
    word(&e, 0x1200064au); // and w10,w18,#3 (wc)
    word(&e, 0x7100095fu); // cmp w10,#2
    unsigned cf_gen = e.len;
    word(&e, 0x54000001u); // b.ne gen (non-32-bit)
    word(&e, 0x71000a3fu); // cmp w17,#2
    unsigned cf_sub32 = e.len;
    word(&e, 0x54000001u); // b.ne sub32
    word(&e, 0x2b0e01bfu); // adds wzr,w13,w14
    word(&e, 0x1a9f37eau); // cset w10,cs
    unsigned cf_st1 = e.len;
    word(&e, 0x14000000u); // b store
    e.words[cf_sub32] |= (e.len - cf_sub32) << 5;
    word(&e, 0x6b0e01bfu); // subs wzr,w13,w14
    word(&e, 0x1a9f27eau); // cset w10,cc
    unsigned cf_st2 = e.len;
    word(&e, 0x14000000u); // b store
    e.words[cf_gen] |= (e.len - cf_gen) << 5;
    word(&e, 0x5280010bu); // movz w11,#8
    word(&e, 0x1aca216bu); // lslv w11,w11,w10
    word(&e, 0x5280080au); // movz w10,#64
    word(&e, 0x4b0b014bu); // sub w11,w10,w11
    word(&e, 0x9acb21aau); // lslv x10,x13,x11
    word(&e, 0x9acb21cbu); // lslv x11,x14,x11
    word(&e, 0x71000a3fu); // cmp w17,#2
    unsigned cf_subg = e.len;
    word(&e, 0x54000001u); // b.ne subg
    word(&e, 0xab0b015fu); // adds xzr,x10,x11
    word(&e, 0x1a9f37eau); // cset w10,cs
    unsigned cf_st3 = e.len;
    word(&e, 0x14000000u); // b store
    e.words[cf_subg] |= (e.len - cf_subg) << 5;
    word(&e, 0xeb0b015fu); // subs xzr,x10,x11
    word(&e, 0x1a9f27eau); // cset w10,cc
    unsigned cf_st4 = e.len;
    word(&e, 0x14000000u); // b store
    e.words[cf_zero] |= (e.len - cf_zero) << 5;
    word(&e, 0xd280000au); // movz x10,#0
    unsigned cf_st5 = e.len;
    word(&e, 0x14000000u); // b store
    e.words[cf_shift] |= (e.len - cf_shift) << 5;
    word(&e, 0x9ace25aau); // lsrv x10,x13,x14
    e.words[cf_st1] |= (e.len - cf_st1) & 0x3ffffffu;
    e.words[cf_st2] |= (e.len - cf_st2) & 0x3ffffffu;
    e.words[cf_st3] |= (e.len - cf_st3) & 0x3ffffffu;
    e.words[cf_st4] |= (e.len - cf_st4) & 0x3ffffffu;
    e.words[cf_st5] |= (e.len - cf_st5) & 0x3ffffffu;
    transfer(&e, false, 9, 19, offsetof(X86System, frame.rflags), 8);
    word(&e, 0xb3400149u); // bfi x9,x10,#0,#1
    transfer(&e, true, 9, 19, offsetof(X86System, frame.rflags), 8);
    e.words[cf_ret] |= (e.len - cf_ret) << 5;
    word(&e, 0xd65f03c0u); // ret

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

    // TRAMP_MISS: a closed block. No lookup, it would lead back here; x1 is
    // where the block's tail is, plus one. An ordinary miss leaves tmp zero.
    h->tramp[TRAMP_MISS] = e.len;
    transfer(&e, true, 1, 20, offsetof(Slice, tmp), 8);
    transfer(&e, true, 2, 19, RIP, 8);
    word(&e, 0xd2800000u); // movz x0,#0
    word(&e, 0x14000000u | (((int32_t)h->tramp[TRAMP_EXIT] - (int32_t)e.len) & 0x3ffffffu));

    // TRAMP_X87_LD80: convert 80-bit s->st[w10] to IEEE binary64 in d2.
    // Input: w10 = slot 0..7, x19 = X86System*. Output: d2 = double, w10 = 1(ok)/0(fail).
    // Preserves ALL registers except x1, x2, x10, d2 and NZCV.
    h->tramp[TRAMP_X87_LD80] = e.len;
    word(&e, 0x91000261u | ((uint32_t)offsetof(X86System, st) << 10)); // add x1,x19,#st
    word(&e, 0x8b0a0942u); // add x2,x10,x10,lsl #2 (5*slot)
    word(&e, 0x8b020421u); // add x1,x1,x2,lsl #1 (&st[slot])
    word(&e, 0xf9400022u); // ldr x2,[x1] (64-bit mantissa)
    word(&e, 0x7940102au); // ldrh w10,[x1,#8] (exp_sign)
    word(&e, 0x12003941u); // and w1,w10,#0x7fff (exp)
    word(&e, 0x530f7d4au); // lsr w10,w10,#15
    word(&e, 0xd341014au); // lsl x10,x10,#63 (sign<<63)
    unsigned ld80_nz = e.len;
    word(&e, 0x35000001u); // cbnz w1,ld80_nz
    unsigned ld80_f0 = e.len;
    word(&e, 0xb5000002u); // cbnz x2,ld80_fail (subnormal)
    word(&e, 0x9e670142u); // fmov d2,x10
    word(&e, 0x5280002au); // movz w10,#1
    word(&e, 0xd65f03c0u); // ret
    e.words[ld80_nz] |= ((e.len - ld80_nz) & 0x7ffffu) << 5;
    unsigned ld80_f1 = e.len;
    word(&e, 0xb6f80002u); // tbz x2,#63,ld80_fail (unnormal)
    word(&e, 0x51400c21u); // sub w1,w1,#3,lsl #12 (-12288)
    word(&e, 0x51300021u); // sub w1,w1,#0xc00 (-3072 -> total -15360)
    word(&e, 0x51000421u); // sub w1,w1,#1 (e - 1)
    word(&e, 0x711ff03fu); // cmp w1,#2044 (require 1 <= e <= 2045)
    unsigned ld80_f2 = e.len;
    word(&e, 0x54000008u); // b.hi ld80_fail
    word(&e, 0x8b01d14au); // add x10,x10,x1,lsl #52
    word(&e, 0xd34bfc41u); // lsr x1,x2,#11 (53-bit mantissa)
    word(&e, 0x92402842u); // and x2,x2,#0x7ff (low 11 bits)
    word(&e, 0x36000041u); // tbz w1,#0,+8 (skip add if lsb==0)
    word(&e, 0x91000442u); // add x2,x2,#1
    word(&e, 0xf110005fu); // cmp x2,#0x400
    word(&e, 0x9a819421u); // cinc x1,x1,hi (csinc x1,x1,x1,ls)
    word(&e, 0x8b01014au); // add x10,x10,x1
    word(&e, 0x9e670142u); // fmov d2,x10
    word(&e, 0x5280002au); // movz w10,#1
    word(&e, 0xd65f03c0u); // ret
    e.words[ld80_f0] |= ((e.len - ld80_f0) & 0x7ffffu) << 5;
    e.words[ld80_f1] |= ((e.len - ld80_f1) & 0x3fffu) << 5;
    e.words[ld80_f2] |= ((e.len - ld80_f2) & 0x7ffffu) << 5;
    word(&e, 0x5280000au); // movz w10,#0
    word(&e, 0xd65f03c0u); // ret

    memcpy(h->code, e.words, 4u * e.len);
    sys_icache_invalidate(h->code, 4u * e.len);
    h->tramp_words = e.len;
    h->code_used = e.len;
    h->tail_low = HVF_ARENA_WORDS;
}

// Drop one engine's claim on the shared VM. The last one destroys it.
static void hvf_vm_release(unsigned index)
{
    os_unfair_lock_lock(&hvf_vm.lock);
    hvf_vm.used &= ~(1u << index);
    if (hvf_vm.refs && !--hvf_vm.refs) {
        atomic_store_explicit(&hvf_vram_size_fast, 0, memory_order_release);
        hvf_vm.vram_mapped = false;
        hc_stop();
        hv_vm_destroy();
        hvf_vm.ram = NULL;
        hvf_vm.size = 0;
    }
    os_unfair_lock_unlock(&hvf_vm.lock);
}

static inline void hvf_run_tlbi_stub(X86HVF *h, uint32_t stub_off, uint64_t arg0);

#if defined(__aarch64__)
// The guest's virtual counter is mach_absolute_time() minus the vCPU's
// offset. The SMP clock reads the host's CNTVCT_EL0, which runs on through
// host sleep. Both tick together while the host is awake, so their distance
// is exact whenever the counter did not move across the middle read. Set the
// offset so the guest reads the host's value; redo it when the distance has
// changed (after a host sleep). False if no exact sample was found.
static bool hvf_align_counter(X86HVF *h, bool force)
{
    for (unsigned tries = 0; tries < (force ? 4096u : 2u); tries++) {
        uint64_t c1 = 0, c2 = 0;
        __asm__ volatile("mrs %0, cntvct_el0" : "=r"(c1));
        uint64_t m = mach_absolute_time();
        __asm__ volatile("mrs %0, cntvct_el0" : "=r"(c2));
        if (c1 != c2) continue;
        uint64_t distance = m - c1;
        if (!force && distance == h->vt_distance) return true;
        if (hv_vcpu_set_vtimer_offset(h->vcpu, distance) != HV_SUCCESS) return false;
        h->vt_distance = distance;
        return true;
    }
    return !force;
}
#endif

// One-time setup for running beside other guest CPUs. The vCPU gets x86
// store ordering in hardware (TSO); without it the path is not used. One CPU
// alone runs without TSO, which costs a little. Inline RDTSC needs the
// guest's virtual counter to equal the host's, which the SMP clock is built
// on, and the 24 MHz counter the emitted arithmetic assumes.
static bool hvf_smp_setup(X86HVF *h, uint64_t cnt_freq)
{
    if (h->smp_ready) return h->tso;
    h->smp_ready = true;
    if (__builtin_available(macOS 15.0, *)) {
        uint64_t v = 0;
        if (hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_ACTLR_EL1, 2u) == HV_SUCCESS &&
            hv_vcpu_get_sys_reg(h->vcpu, HV_SYS_REG_ACTLR_EL1, &v) == HV_SUCCESS && (v & 2u))
            h->tso = true;
    }
#if defined(__aarch64__)
    if (h->tso && cnt_freq == 24000000u && hvf_align_counter(h, true)) {
        bool ok = true;
        for (unsigned k = 0; k < 4 && ok; k++) {
            uint64_t before = 0, after = 0;
            __asm__ volatile("mrs %0, cntvct_el0" : "=r"(before));
            hvf_run_tlbi_stub(h, 0xc0, 0);
            __asm__ volatile("mrs %0, cntvct_el0" : "=r"(after));
            ok = h->stub_x0 >= before && h->stub_x0 <= after;
        }
        h->tsc_inline = ok;
    }
#else
    (void)cnt_freq;
#endif
    return h->tso;
}

static X86HVF *x86_hvf_ensure(X86HVF **hp, X86Memory *mem)
{
    if (*hp) {
        X86HVF *h = *hp;
        if (h->disabled || !h->vm_ok) return NULL;
        if (h->ram_mapped && h->guest_ram == mem->ram && h->guest_size == mem->size) return h;
        // Guest RAM pointer or size changed: remap cleanly. Not possible
        // while another vCPU's engine uses the same mapping.
        os_unfair_lock_lock(&hvf_vm.lock);
        bool shared = hvf_vm.refs > 1;
        if (!shared) { hvf_vm.ram = mem->ram; hvf_vm.size = mem->size; }
        os_unfair_lock_unlock(&hvf_vm.lock);
        if (shared) { h->disabled = true; return NULL; }
        if (h->ram_mapped) {
            hvf_unmap_guest_ram(h->guest_size);
            h->ram_mapped = false;
            hvf_flush_all_pt_now(h);
            hvf_flush_arena_now(h);
        }
        if (((uintptr_t)mem->ram & 16383u) || (mem->size & 16383u) || mem->size > (UINT64_C(6) << 30))
            return NULL;
        if (!hvf_map_guest_ram(mem->ram, mem->size)) {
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
    if (((uintptr_t)mem->ram & 16383u) || (mem->size & 16383u) || mem->size > (UINT64_C(6) << 30)) {
        h->disabled = true;
        return NULL;
    }
    os_unfair_lock_lock(&hvf_vm.lock);
    bool first = hvf_vm.refs == 0;
    unsigned index = 0;
    while (index < HVF_MAX_ENGINES && (hvf_vm.used & (1u << index))) index++;
    if (index == HVF_MAX_ENGINES || (!first && (hvf_vm.ram != mem->ram || hvf_vm.size != mem->size)) ||
        (first && hv_vm_create(NULL) != HV_SUCCESS)) {
        os_unfair_lock_unlock(&hvf_vm.lock);
        h->disabled = true;
        return NULL;
    }
    hvf_vm.refs++;
    hvf_vm.used |= 1u << index;
    if (first) { hc_start(); hvf_vm.ram = mem->ram; hvf_vm.size = mem->size; }
    os_unfair_lock_unlock(&hvf_vm.lock);
    h->index = index;
    h->ipa = HVF_ENG_IPA_BASE + ((uint64_t)index << 30);
    h->eng = mmap(NULL, HVF_ENG_SIZE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    h->block_data = calloc((size_t)HVF_SETS * HVF_WAYS, sizeof(HVFBlockData));
    h->alloc_cap = 65536;
    h->page_head = calloc(HVF_PAGES, sizeof *h->page_head);
    h->page_links = calloc((size_t)HVF_SETS * HVF_WAYS * 2, sizeof *h->page_links);
    env = getenv("PT_XNU_PAGE_MAPS");
    if (!env || atoi(env)) h->page_base = calloc(HVF_PAGES, sizeof *h->page_base);
    env = getenv("PT_XNU_NARROW"); // 0: any such change drops every mapping
    if (!env || atoi(env)) h->rw_home = calloc(HVF_PAGES, sizeof *h->rw_home);
    h->rw_gen = 1;
    h->ext_lock = OS_UNFAIR_LOCK_INIT;
    env = getenv("PT_XNU_PAGE_CODE");
    h->page_lists = h->page_head && h->page_links && !(env && atoi(env) == 0);
    h->alloc_order = calloc(h->alloc_cap, sizeof(HVFAllocEntry));
    if (h->eng == MAP_FAILED || !h->block_data || !h->alloc_order) {
        if (h->eng && h->eng != MAP_FAILED) munmap(h->eng, HVF_ENG_SIZE);
        free(h->block_data); free(h->alloc_order);
        hvf_vm_release(index);
        h->eng = NULL; h->block_data = NULL; h->alloc_order = NULL;
        h->disabled = true;
        return NULL;
    }
    bool eng_mapped = hv_vm_map(h->eng, h->ipa, HVF_ENG_SIZE,
                                HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC) == HV_SUCCESS;
    if (!eng_mapped ||
        (first && !hvf_map_guest_ram(mem->ram, mem->size)) ||
        hv_vcpu_create(&h->vcpu, &h->exit, NULL) != HV_SUCCESS) {
        if (eng_mapped) hv_vm_unmap(h->ipa, HVF_ENG_SIZE);
        hvf_vm_release(index);
        munmap(h->eng, HVF_ENG_SIZE);
        free(h->block_data); free(h->alloc_order);
        h->eng = NULL; h->block_data = NULL; h->alloc_order = NULL;
        h->disabled = true;
        return NULL;
    }
    if (first) {
        os_unfair_lock_lock(&hvf_vm.lock);
        if (hvf_vm.vram_host && hvf_vm.vram_size && !hvf_vm.vram_mapped &&
            hv_vm_map(hvf_vm.vram_host, hvf_vm.vram_ipa, hvf_vm.vram_size, 0) == HV_SUCCESS) {
            hvf_vm.vram_mapped = true;
            size_t granules = hvf_vm.vram_size >> 14;
            for (size_t g = 0; g < granules; g++) {
                if (hvf_vm.vram_prot[g])
                    hv_vm_protect(hvf_vm.vram_ipa + ((uint64_t)g << 14), 16384u, hvf_vram_hv_flags(hvf_vm.vram_prot[g]));
            }
            atomic_store_explicit(&hvf_vram_ipa_fast, hvf_vm.vram_ipa, memory_order_relaxed);
            atomic_store_explicit(&hvf_vram_size_fast, hvf_vm.vram_size, memory_order_release);
        }
        os_unfair_lock_unlock(&hvf_vm.lock);
    }
    h->pt_mark_cap = mem->size >> 12;
    __atomic_store_n(&h->pt_mark, calloc(h->pt_mark_cap ? h->pt_mark_cap : 1, sizeof *h->pt_mark), __ATOMIC_RELEASE);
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
        memset(hvf_slot_l0(h, i), 0, 4096u);
    }
    // Shared TTBR1_EL1 L1 table (T1SZ=28, 36-bit high VA): map 1 GiB engine block at l1[8] = HVF_ENG_VA.
    // UXN=1, PXN=0, nG=0 (global), AF=1, SH=IS, Attr0=Normal WB, L1 block.
    uint64_t *t1 = (uint64_t *)(h->eng + HVF_O_TTBR1);
    memset(t1, 0, 4096u);
    t1[8] = h->ipa | (UINT64_C(1) << 54) | (1u << 10) | (3u << 8) | 1u;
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
    // +0xc0: read the virtual counter into x0
    tl[48] = 0xd53be040u; tl[49] = 0xd4200020u;
    sys_icache_invalidate(h->eng + HVF_O_VEC, 8192);

    hvf_init_trampolines(h);

    uint64_t mmfr0 = 0, sctlr = 0;
    hv_vcpu_get_sys_reg(h->vcpu, HV_SYS_REG_ID_AA64MMFR0_EL1, &mmfr0);
    h->as16 = ((mmfr0 >> 4) & 15u) == 2;
    // Each engine draws from its own ASID range: the vCPUs share a VM, so
    // the same ASID on two of them would name two different address spaces.
    unsigned asid_span = h->as16 ? 16384u : 64u;
    h->asid_first = h->index * asid_span + 2u;
    h->asid_next = h->asid_first;
    h->asid_last = (h->index + 1u) * asid_span - 3u;

    hv_vcpu_set_trap_debug_exceptions(h->vcpu, true);
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_MAIR_EL1, 0xffu);
    // TTBR0: 4 KiB granule (TG0=0), 48-bit VA (T0SZ=16, 4-level L0..L3), Inner/Outer WBWA, IS.
    // TTBR1: 4 KiB granule (TG1=2), 36-bit VA (T1SZ=28, 3-level L1..L3), Inner/Outer WBWA, IS, A1=0 (TTBR0 ASID).
    // IPS=40-bit (2), 16-bit ASID (when supported).
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_TCR_EL1,
                        16u | (1u << 8) | (1u << 10) | (3u << 12) |
                        (28u << 16) | (1u << 24) | (1u << 26) | (3u << 28) |
                        (UINT64_C(2) << 30) | (UINT64_C(2) << 32) |
                        ((uint64_t)h->as16 << 36));
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_TTBR0_EL1,
                        hvf_eng_ipa(h, hvf_slot_l0(h, 0)) | ((uint64_t)(h->asid_first - 1u) << 48));
    hv_vcpu_set_sys_reg(h->vcpu, HV_SYS_REG_TTBR1_EL1, hvf_eng_ipa(h, t1));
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
        if (hc.trace) fprintf(stderr,"HVF cache engine%u local=%llu peer=%llu disk=%llu\n",
                              h->index,h->local_hits,h->peer_hits,h->disk_hits);
        hv_vcpu_destroy(h->vcpu);
        hv_vm_unmap(h->ipa, HVF_ENG_SIZE);
        hvf_vm_release(h->index);
    }
    if (h->eng && h->eng != MAP_FAILED) munmap(h->eng, HVF_ENG_SIZE);
    free(h->pt_mark);
    free(h->block_data);
    free(h->alloc_order);
    free(h->page_head);
    free(h->page_links);
    free(h->page_base);
    free(h->rw_home);
    free(h->unsettled);
    free(h);
}

static inline bool hvf_is_x87_trans(uint64_t imm)
{
    unsigned op = (unsigned)(imm >> 8), m = (unsigned)(imm & 255);
    return op == 0xd9 && ((m >= 0xe9 && m <= 0xed) || m == 0xf0 || m == 0xf1 || m == 0xf3 || m == 0xf9 || m >= 0xfc);
}

static bool hvf_ext_to_double(const uint8_t in[10], double *out)
{
    uint16_t exponent;
    uint64_t mantissa;
    memcpy(&mantissa, in, 8);
    memcpy(&exponent, in + 8, 2);
    uint64_t bits = ((uint64_t)exponent & 32768u) << 48;
    exponent &= 32767u;
    if (!exponent && !mantissa) { memcpy(out, &bits, 8); return true; }
    if (!(mantissa >> 63)) return false;
    if (exponent == 32767u) return false;
    int e = (int)exponent - 16383 + 1023;
    if (e >= 2047) return false;
    if (e < -52) { memcpy(out, &bits, 8); return true; }
    unsigned shift = e > 0 ? 11u : (unsigned)(12 - e);
    __uint128_t m = mantissa;
    uint64_t rounded = (uint64_t)((m + (((__uint128_t)1 << (shift - 1)) - 1) + ((m >> shift) & 1u)) >> shift);
    bits |= (e > 0 ? (uint64_t)(e - 1) << 52 : 0) + rounded;
    memcpy(out, &bits, 8);
    return isfinite(*out);
}

static inline bool hvf_x87_read_fp64(const X86System *s, unsigned idx, double *out)
{
    if (!(s->ftw & (1u << idx))) return false;
    if (s->st_fp64_mask & (1u << idx)) {
        *out = s->st_fp64[idx];
        return isfinite(*out);
    }
    return hvf_ext_to_double(s->st[idx], out);
}

static bool hvf_exec_x87_trans(X86System *s, unsigned imm)
{
    if (!s->fpu_initialized || (s->cr0 & 12)) return false;
    unsigned m = imm & 255u;
    if (m >= 0xe9 && m <= 0xed) {
        if (s->fcw & 0xc00u) return false;
        unsigned top = ((s->fsw >> 11) + 7u) & 7u;
        if (s->ftw & (1u << top)) return false;
        static const uint64_t mantissa[5] = {
            0xd49a784bcd1b8afeull, 0xb8aa3b295c17f0bcull,
            0xc90fdaa22168c235ull, 0x9a209a84fbcff799ull,
            0xb17217f7d1cf79acull
        };
        static const uint16_t exp[5] = { 16384, 16383, 16384, 16381, 16382 };
        memcpy(s->st[top], &mantissa[m - 0xe9], 8);
        memcpy(s->st[top] + 8, &exp[m - 0xe9], 2);
        s->ftw |= (uint8_t)(1u << top);
        s->st_fp64_mask &= (uint8_t)~(1u << top);
        s->fsw = (uint16_t)((s->fsw & ~0x3800u) | (top << 11));
        return true;
    }
    if ((s->fcw & 0x3f) != 0x3f) return false;
    unsigned top = (s->fsw >> 11) & 7u, next = (top + 1u) & 7u;
    double value;
    if (!hvf_x87_read_fp64(s, top, &value)) return false;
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
        double y;
        if (!hvf_x87_read_fp64(s, next, &y)) return false;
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

// x87 instructions whose translation computes under FPCR, which has SSE's
// rounding mode. Not the ones about control and status words, nor FWAIT.
static inline bool hvf_x87_rounds(const Ins *i)
{
    return i->kind == X87_REG || i->kind == X87_TRANSFER || i->kind == X87_ARITH ||
           (i->kind == X87_OP && i->imm != 0xdfe0 && i->imm != 0x9b && !is_x87_cw(i));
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
        (k == DIV_WIDE && i->width != 8) || k == CMP_PAIR || k == POPFLAGS)
        return false;
    if (k == BIT && i->store) return false;
    if (k == CLEAR_FLAG && i->imm == 512) return false;
    if (k == PUSH_MEMORY && i->width != 4 && i->width != 8) return false;
    if (k == INDIRECT && i->call && i->width != 4 && i->width != 8) return false;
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

// The instruction cache may still hold what was in the arena. Invalidating is
// cheap, waiting for it is not, so all changes since the last run share one
// wait. Only this vCPU runs code from its arena.
static inline void hvf_sync_code(X86HVF *h)
{
#if defined(__aarch64__)
    if (!h->fresh_count) return;
    __asm__ volatile("dsb ish");
    for (unsigned k = 0; k < h->fresh_count; k++) {
        uintptr_t p = (uintptr_t)(h->code + h->fresh[k].at) & ~(uintptr_t)63;
        uintptr_t end = (uintptr_t)(h->code + h->fresh[k].at + h->fresh[k].words);
        for (; p < end; p += 64) __asm__ volatile("ic ivau, %0" :: "r"(p));
    }
    __asm__ volatile("dsb ish\n\tisb");
#endif
    h->fresh_count = 0;
}

static inline void hvf_code_written(X86HVF *h, uint32_t at, uint32_t words)
{
    if (h->fresh_count == sizeof h->fresh / sizeof *h->fresh) hvf_sync_code(h);
    h->fresh[h->fresh_count].at = at;
    h->fresh[h->fresh_count++].words = words;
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
            hvf_code_written(h, pw, 1);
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

static inline uint64_t *hvf_pool_alloc(X86HVF *h)
{
    uint64_t *p = (uint64_t *)(h->eng + HVF_O_PT_POOL + (size_t)(h->pt_pool_used++) * 4096u);
    memset(p, 0, 4096u);
    return p;
}

// Returns 0=new leaf, 1=replaced existing leaf (needs TLBI), 2=flushed PT pool (TTBR0 changed).
static int hvf_map_page(X86HVF *h, HVFSlot *sl, uint64_t va, uint64_t pa, bool writable)
{
    unsigned si = (unsigned)(sl - h->slots);
    int status = 0;
    if (h->pt_pool_used + 3u > HVF_PT_POOL_PAGES) {
        hvf_flush_all_pt_now(h);
        status = 2;
    }
    unsigned l0_idx = (unsigned)((va >> 39) & 511u);
    unsigned l1_idx = (unsigned)((va >> 30) & 511u);
    unsigned l2_idx = (unsigned)((va >> 21) & 511u);
    unsigned l3_idx = (unsigned)((va >> 12) & 511u);
    uint64_t *l0 = hvf_slot_l0(h, si);
    uint64_t d0 = l0[l0_idx];
    uint64_t *l1;
    if (!(d0 & 1u)) {
        l1 = hvf_pool_alloc(h);
        l0[l0_idx] = hvf_eng_ipa(h, l1) | 3u;
    } else {
        l1 = (uint64_t *)(h->eng + ((d0 & UINT64_C(0xfffffffff000)) - h->ipa));
    }
    uint64_t d1 = l1[l1_idx];
    uint64_t *l2;
    if (!(d1 & 1u)) {
        l2 = hvf_pool_alloc(h);
        uint64_t entry = hvf_eng_ipa(h, l2) | 3u;
        l1[l1_idx] = entry;
        if (!sl->wide && l0_idx == 0 && l1_idx == 0)
            l1[4] = entry; // 4..5 GiB alias for 32-bit wrap
    } else {
        l2 = (uint64_t *)(h->eng + ((d1 & UINT64_C(0xfffffffff000)) - h->ipa));
    }
    uint64_t d2 = l2[l2_idx];
    uint64_t *l3;
    if (!(d2 & 1u)) {
        l3 = hvf_pool_alloc(h);
        l2[l2_idx] = hvf_eng_ipa(h, l3) | 3u;
    } else {
        l3 = (uint64_t *)(h->eng + ((d2 & UINT64_C(0xfffffffff000)) - h->ipa));
    }
    // 4 KiB L3 leaf: UXN|PXN (3<<53), nG (1<<11), AF (1<<10), SH_IS (3<<8), AP (0=RW, 0x80=RO), VALID_L3 (3)
    uint64_t old_leaf = l3[l3_idx];
    uint64_t leaf = (pa & ~UINT64_C(4095)) | (UINT64_C(3) << 53) | (UINT64_C(1) << 11) | (writable ? 0x703u : 0x783u);
    l3[l3_idx] = leaf;
    if (writable) hvf_note_writable(h, si, va, pa >> 12);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if (status == 2) return 2;
    return (old_leaf & 1u) ? 1 : 0;
}

#endif // PT_X86_HVF
