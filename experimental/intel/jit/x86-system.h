// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "x86-interp.h"
#include "x86-smc.h"
#include "x86-smp.h"

#define PT_HPET_ID UINT32_C(0x8086a201)

// Optional platform. The board owns all device state and guest DMA.
typedef struct {
    int64_t epoch;
    uint8_t cmos[256], index[2];
} X86RTC;

typedef struct X86Bus X86Bus;
struct X86Bus {
    bool (*config)(X86Bus *, uint32_t, unsigned, uint64_t *, bool);
    bool (*mmio)(X86Bus *, X86Memory *, uint64_t, unsigned, uint64_t *, bool);
#ifdef PT_XNU_PRIMARY
    bool (*video)(X86Bus *, uint64_t, void *, unsigned, bool);
#endif
#ifdef PT_NATIVE_PROBE
    unsigned gpu_stage;
    // The graphics suite's results (gfx-tests.h): bit 31 marks one as told.
    uint32_t gfx[64], gfx_summary;
    uint32_t *gfx_pictures; // when wanted: 64 tests, two pictures of 64x64 each
#endif
    uint32_t levels;
    X86RTC rtc;
};

// Flat ring 0/3 CPU. LMA with a 32-bit CS means compatibility mode.
typedef struct {
    X86Frame frame;
    uint64_t cr0, cr2, cr4, efer;
    uint64_t gdt, idt, gs_base, kernel_gs_base;
    uint64_t sysenter[3], star, lstar, cstar, sfmask;
    uint16_t gdt_limit, idt_limit, segment[6], tr, ldt;
    bool code64;
    uint64_t ticks;
    unsigned cr3_writes;
    uint8_t pic_mask[2];
    uint64_t timer_start, deadline;
    unsigned interrupts, page_faults;
    bool shadow;
    uint8_t pending, in_service;
    uint32_t timer_initial, timer_divide;
    uint16_t fcw, fsw;
    uint32_t mxcsr;
    bool fpu_initialized;
    unsigned apic_reads;
    uint32_t svr, tpr, ldr, dfr, lvt[6];
    uint16_t pm_enable, pm_control;
    bool reset_request; // the guest asked for a platform reset
    uint64_t monitored_line;
    unsigned idle_waits;
    unsigned idle_quantum; // single-CPU idle cap in ticks, zero for unpaced runs
    // One processor on the deterministic clock: true while a device waits
    // for the host (a disc read). Idle guest time then follows host time
    // instead of jumping to the next timer, so the guest's own timeouts
    // measure the device, not the jump.
    bool (*idle_hold)(void *);
    void *idle_hold_ctx;
    bool monitor_armed;
    uint32_t io_select, io_id, routes[48];
    uint64_t hpet_count, hpet_epoch, hpet_match[3];
    uint32_t hpet_mode[3];
    unsigned hpet_accesses;
    bool hpet_enabled, hpet_legacy, hpet_fired[3];
    uint32_t hpet_status, pci_address;
    X86Bus *bus;
    uint8_t xmm[16][16];
    uint8_t st[8][10], ftw;
    uint8_t st_fp64_mask;
    bool fast_x87;
    double st_fp64[8];
    X86SMC *smc;
    X86SMP *smp;
    uint8_t apic_id;
    bool real_mode;
    bool sleep_request; // SLP_EN for a state other than S5; the machine's owner resumes the CPU
    uint64_t cs_base;
    uint32_t icr_lo, icr_hi;
    uint32_t lapic_isr[8];
    uint64_t tlb_flushes;
#ifdef PT_XNU_PROFILE
    unsigned *profile_opcode;
    uint64_t translated_fences[3], precise_ae[11];
#endif
} X86System;

// FWAIT checks TS only with MP set, ignores EM, and gives #NM priority
// over a pending x87 error. Legacy external error signaling stays guarded.
static inline int x86_wait_vector(const X86System *s)
{
    if ((s->cr0&10)==10) return 7;
    if (!(s->fsw&128)) return 0;
    return (s->cr0&32) ? 16 : -1;
}

// CR3 lives in X86Memory. All execution is bounded by the caller.
// One step retires one instruction, one REP element or one IRQ entry.
// Stop before unsupported instructions. Never delegate to another CPU.
X86Step x86_system_step(X86Memory *, X86System *);

#ifdef PT_XNU_PROFILE
// One reason for the precise retry, reset at the start of each DBT slice.
typedef enum {
    RETRY_OTHER, RETRY_SPLIT, RETRY_EMPTY, RETRY_ROOT, RETRY_INDEX,
    RETRY_CHANGED, RETRY_COUNT
} X86Retry;
extern _Thread_local X86Retry x86_retry;
extern _Thread_local uint64_t x86_changed, x86_refilled;
extern _Thread_local uint64_t x86_f7_u32[2][8];
#endif

// Native block guards. Use only within a serialized, event-free interval.
// A data miss must retry at the original RIP, including for MMIO and faults.
extern uint64_t x86_idle_skipped_ticks;
extern unsigned x86_sleep_requests;
unsigned x86_block_budget(const X86System *, unsigned limit);
// On success the returned path belongs to the per-thread fetch cache.
// Consume it before the next instruction fetch. Data-only hits cannot evict it.
const uint8_t *x86_block_code(X86Memory *, const X86System *, const X86Path **);
enum { X87_LOAD, X87_INTEGER, X87_STORE, X87_POP, X87_FIST, X87_FISTP, X87_FISTTP };
X86Step x86_block_data(X86System *,X86Memory *,uint64_t,unsigned,uint64_t *,bool);
bool x86_block_port(X86System *,X86Memory *,unsigned);
bool x86_block_trap(X86System *,X86Memory *,unsigned,uint64_t,const X86Step *,bool);
int x86_block_events(X86System *,X86Memory *);
bool x86_block_fp(X86System *, X86Memory *, uint64_t, unsigned, X86Step *failure);
bool x86_block_x87(X86System *, X86Memory *, uint64_t, unsigned, X86Step *failure);
bool x86_stack_transfer(X86System *, uint8_t *ram, unsigned width, unsigned action);
// Log the physical pages the calling thread resolves for writing, from begin
// to end. False from end: more than X86_STEP_WRITES pages, the list is partial.
enum { X86_STEP_WRITES = 16 };
void x86_step_writes_begin(void);
bool x86_step_writes_end(const uint64_t **pfn, unsigned *count);
bool x86_stack_arith(X86System *, const uint8_t *ram, unsigned encoding);
void x86_x87_sync_readonly(X86System *);
void x86_x87_sync_all(X86System *);
static inline void x86_x87_sync(X86System *s)
{
    if (__builtin_expect(s->st_fp64_mask != 0, 0)) x86_x87_sync_all(s);
}
// Decoded system instructions. End the slice on a successful transition.
bool x86_block_segment(X86System *, X86Memory *, uint64_t source, unsigned which, bool memory);
bool x86_block_iret(X86System *, X86Memory *);
bool x86_block_fx(X86System *, X86Memory *, uint64_t va, unsigned field, X86Step *failure);
void x86_block_cpuid(X86System *, X86Memory *);
bool x86_block_monitor(X86System *, X86Memory *, unsigned m, bool addr32);
bool x86_block_table(X86System *, X86Memory *, uint64_t, unsigned operation, bool memory);
bool x86_block_far_return(X86System *, X86Memory *);
bool x86_block_msr(X86System *, unsigned op);
// Terminal kernel MOV only. A successful device access ends the event slice.
bool x86_block_device_access(X86Memory *, X86System *, uint64_t va, unsigned bytes, uint64_t *value, bool store);
uint8_t *x86_block_ram(X86Memory *, const X86System *, uint64_t va, unsigned size, bool store);
bool x86_string_pages(X86Memory *, const X86System *, uint8_t **dst, const uint8_t **src);
// Stable only while stores target this page and no other mappings change.
uint8_t *x86_block_store(X86Memory *mem, const X86System *s, uint64_t va, unsigned size, bool *stable);
