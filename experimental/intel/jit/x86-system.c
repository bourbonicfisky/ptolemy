// SPDX-License-Identifier: GPL-2.0-or-later
#define _DARWIN_C_SOURCE
#include <time.h>
#include <math.h>
#include <fenv.h>
#include "x86-system.h"
#include "x86-flags.h"
#include <stdio.h>
#include <string.h>

#ifdef __aarch64__
#define PT_NO_SIMD __attribute__((target("+nofp,+nosimd")))
#else
#define PT_NO_SIMD
#endif

enum { AX, CX, DX, BX, SP, BP, SI, DI };
enum { PAE = 32, WP = 65536, LME = 256, LMA = 1024, NXE = 2048 };
#define PG (UINT64_C(1) << 31)
#define TRY(expr) do { X86Step step_ = (expr); if (step_.status) return step_; } while (0)
#define STOP return (X86Step){ STEP_UNSUPPORTED, s->frame.rip, 0 }
#define OK ((X86Step){0})
#define DIVIDE_ERROR do { d->fault = FAULT_DIVIDE; STOP; } while (0)

typedef struct {
    X86Memory *mem;
    X86System *cpu;
    uint64_t pc;
    const uint8_t *fetch_page;
    unsigned rex, length;
    bool gs, addr32, scalar, cs_override, lock;
    uint8_t fault; // the exception behind a refusal, if not an undefined instruction
} Decode;
enum { FAULT_UNDEFINED, FAULT_DIVIDE, FAULT_PROTECTION };

typedef struct {
    bool memory, relative;
    unsigned reg;
    uint64_t base;
} Operand;

static X86Step fault(X86WalkStatus status, uint64_t va, unsigned error)
{
    StepStatus kind = status == X86_PAGE_FAULT ? STEP_PAGE_FAULT :
                      status == X86_NONCANONICAL ? STEP_NONCANONICAL : STEP_UNSUPPORTED;
    return (X86Step){ kind, va, error };
}

static unsigned timer_scale(const X86System *s)
{
    unsigned code = (s->timer_divide & 3) | ((s->timer_divide & 8) >> 1);
    return 20u << ((code + 1) & 7);
}

static inline uint64_t sys_now_ticks(const X86System *s)
{
    return s->smp ? x86_smp_now_ticks(s->smp) : s->ticks;
}

// HPET is clocked at 10 MHz. Its 64-bit main counter stops while disabled.
// Timers support edge-triggered one-shots routed through the IOAPIC.
static uint64_t counter(const X86System *s)
{
    if (s->smp) {
        const X86SMP *p = s->smp;
        uint64_t now = x86_smp_now_ticks(p);
        return p->hpet_count + (p->hpet_enabled && now > p->hpet_epoch ? (now - p->hpet_epoch) / 200 : 0);
    }
    return s->hpet_count + (s->hpet_enabled ? (s->ticks - s->hpet_epoch) / 200 : 0);
}

static uint64_t next_hpet_locked(const X86System *s, unsigned *timer);

static inline void smp_refresh_hpet_next_locked(const X86System *s)
{
    if (!s->smp) return;
    unsigned t = 0;
    uint64_t when = next_hpet_locked(s, &t);
    __atomic_store_n(&s->smp->hpet_next_ticks, when, __ATOMIC_RELEASE);
}

static X86Step hpet(X86System *s, unsigned off, unsigned bytes, uint64_t *value, bool store)
{
    unsigned shift = (off & 4) * 8;
    uint64_t mask = width_mask(bytes) << shift;
    uint64_t bits = (*value << shift) & mask, v = 0;
    unsigned reg = off & ~7u;
    ++s->hpet_accesses;
    X86SMP *p = s->smp;
    if (p) os_unfair_lock_lock(&p->platform_lock);
    bool *h_enabled = p ? &p->hpet_enabled : &s->hpet_enabled;
    bool *h_legacy = p ? &p->hpet_legacy : &s->hpet_legacy;
    uint64_t *h_count = p ? &p->hpet_count : &s->hpet_count;
    uint64_t *h_epoch = p ? &p->hpet_epoch : &s->hpet_epoch;
    uint32_t *h_status = p ? &p->hpet_status : &s->hpet_status;
    uint32_t *h_mode = p ? p->hpet_mode : s->hpet_mode;
    uint64_t *h_match = p ? p->hpet_match : s->hpet_match;
    bool *h_fired = p ? p->hpet_fired : s->hpet_fired;
    uint64_t now = sys_now_ticks(s);
    bool bad = false;
    if (reg == 0) {
        v = (UINT64_C(100000000) << 32) | PT_HPET_ID;
    } else if (reg == 0x10) {
        v = *h_enabled | (*h_legacy << 1);
        if (store && !shift) {
            *h_legacy = (bits & 2) != 0;
            *h_count = counter(s);
            *h_epoch = now;
            *h_enabled = bits & 1;
        }
    } else if (reg == 0x20) {
        v = *h_status;
        if (store) *h_status &= ~bits;
    } else if (reg == 0xf0) {
        v = counter(s);
        if (store) {
            *h_count = (v & ~mask) | bits;
            *h_epoch = now;
        }
    } else if (reg >= 0x100 && reg < 0x160) {
        unsigned i = (reg - 0x100) / 32;
        if (!(reg & 31)) {
            v = UINT64_C(0x00ffffff00000020) | h_mode[i];
            if (store && !shift) {
                if ((bits & 4) && (bits & 0x4108)) bad = true;
                else h_mode[i] = bits & 0x3e06;
            }
        } else if ((reg & 31) == 8) {
            v = h_match[i];
            if (store) {
                h_match[i] = (v & ~mask) | bits;
                h_fired[i] = false;
            }
        }
    } else bad = true;
    if (p) {
        if (store) smp_refresh_hpet_next_locked(s);
        os_unfair_lock_unlock(&p->platform_lock);
    }
    if (bad) STOP;
    if (!store) *value = (v & mask) >> shift;
    return OK;
}

static uint64_t next_hpet_locked(const X86System *s, unsigned *timer)
{
    const X86SMP *p = s->smp;
    bool enabled = p ? p->hpet_enabled : s->hpet_enabled;
    if (!enabled) return 0;
    const uint32_t *h_mode = p ? p->hpet_mode : s->hpet_mode;
    const uint64_t *h_match = p ? p->hpet_match : s->hpet_match;
    const bool *h_fired = p ? p->hpet_fired : s->hpet_fired;
    uint64_t h_count = p ? p->hpet_count : s->hpet_count;
    uint64_t h_epoch = p ? p->hpet_epoch : s->hpet_epoch;
    uint64_t next = 0;
    for (unsigned i = 0; i < 3; i++) {
        if (!(h_mode[i] & 4) || h_fired[i]) continue;
        uint64_t delta = h_match[i] - h_count;
        if (delta > (UINT64_MAX - h_epoch) / 200) continue;
        uint64_t when = h_epoch + 200 * delta;
        if (!next || when < next) {
            next = when;
            *timer = i;
        }
    }
    return next;
}

static uint64_t next_hpet(const X86System *s, unsigned *timer)
{
    if (!s->smp) return next_hpet_locked(s, timer);
    (void)timer;
    return __atomic_load_n(&s->smp->hpet_next_ticks, __ATOMIC_ACQUIRE);
}

static unsigned smp_resolve_dest(X86SMP *smp, unsigned self, unsigned dest, bool logical, unsigned shorthand)
{
    unsigned all = (1u << smp->ncpu) - 1u;
    if (shorthand == 1) return 1u << self;
    if (shorthand == 2) return all;
    if (shorthand == 3) return all & ~(1u << self);
    if (!logical) {
        if (dest == 0xff) return all;
        return dest < smp->ncpu ? (1u << dest) : 0;
    }
    unsigned mask = 0;
    for (unsigned c = 0; c < smp->ncpu; c++) {
        uint32_t ldr = __atomic_load_n(&smp->ldr[c], __ATOMIC_ACQUIRE) >> 24;
        if (ldr & dest) mask |= 1u << c;
    }
    return mask;
}

static X86Step device(Decode *d, uint64_t va, unsigned bytes, uint64_t *value, bool store)
{
    X86System *s = d->cpu;
    X86Walk w = x86_device_walk(d->mem, va, store ? X86_WRITE : X86_READ);
    if (w.status != X86_MAPPED) return fault(w.status, va, w.error);
    if ((w.physical & ~UINT64_C(4095)) == 0xfed00000)
        return hpet(s, w.physical & 4095, bytes, value, store);
    if (s->bus) {
        if (s->smp) os_unfair_lock_lock(&s->smp->platform_lock);
        bool handled = s->bus->mmio(s->bus, d->mem, w.physical, bytes, value, store);
        if (s->smp) os_unfair_lock_unlock(&s->smp->platform_lock);
        if (handled) return OK;
    }
    if (bytes != 4) STOP;
    if ((w.physical & ~UINT64_C(4095)) == 0xfec00000) {
        // Single IOAPIC. Retain the guest's routing table.
        X86SMP *p = s->smp;
        if (p) os_unfair_lock_lock(&p->platform_lock);
        uint32_t *io_sel = p ? &p->io_select : &s->io_select;
        uint32_t *io_id = p ? &p->io_id : &s->io_id;
        uint32_t *routes = p ? p->routes : s->routes;
        unsigned i = *io_sel;
        bool bad = false;
        if (w.physical == 0xfec00000) {
            if (store) *io_sel = *value & 255;
            else *value = i;
        } else if (w.physical != 0xfec00010) bad = true;
        else if (i == 0 || i == 2) {
            if (store && i == 0) *io_id = *value & 0x0f000000;
            if (!store) *value = *io_id;
        } else if (i == 1) {
            if (!store) *value = (23u << 16) | 0x11;
        } else if (i >= 16 && i < 64) {
            if (store) routes[i-16] = *value & (i & 1 ? 0xff000000 : 0x1afff);
            else *value = routes[i-16];
        } else bad = true;
        if (p) os_unfair_lock_unlock(&p->platform_lock);
        if (bad) STOP;
        return OK;
    }
    if ((w.physical & ~UINT64_C(4095)) != 0xfee00000)
        return fault(X86_FALLBACK, va, 0);
    unsigned offset = w.physical & 4095;
    if (offset == 0x20 || (!store && offset == 0x30)) {
        if (!store) {
            *value = offset == 0x20 ? ((uint32_t)s->apic_id << 24) : 0x50014;
            s->apic_reads++;
        }
        return OK;
    }
    if (offset == 0xa0 && !store) {
        unsigned isr = s->smp ? x86_smp_highest_bit(s->lapic_isr) : s->in_service;
        unsigned ppr = (s->tpr & 0xf0u) >= (isr & 0xf0u) ? (s->tpr & 0xffu) : (isr & 0xf0u);
        *value = ppr;
        return OK;
    }
    if (offset == 0x3e0) {
        if (store) {
            if (!s->smp && s->timer_initial && s->timer_divide != (*value & 11)) STOP;
            s->timer_divide = *value & 11;
        } else *value = s->timer_divide;
        return OK;
    }
    if (offset == 0x380) {
        if (store) {
            uint64_t now = sys_now_ticks(s);
            s->timer_initial = *value;
            s->timer_start = now;
            s->deadline = s->timer_initial ?
                now + (uint64_t)s->timer_initial * timer_scale(s) : 0;
        } else *value = s->timer_initial;
        return OK;
    }
    if (offset == 0x390 && !store) {
        uint64_t now = sys_now_ticks(s);
        uint64_t elapsed = now > s->timer_start ? (now - s->timer_start) / timer_scale(s) : 0;
        if ((s->lvt[0] & (1u << 17)) && s->timer_initial)
            elapsed %= s->timer_initial;
        *value = elapsed < s->timer_initial ? s->timer_initial - elapsed : 0;
        return OK;
    }
    if (offset == 0xb0 && store) {
        if (s->smp) {
            unsigned isr = x86_smp_highest_bit(s->lapic_isr);
            if (isr) {
                s->lapic_isr[isr >> 5] &= ~(1u << (isr & 31));
                __atomic_fetch_and(&s->smp->vcpu[s->apic_id].isr[isr >> 5], ~(1u << (isr & 31)), __ATOMIC_ACQ_REL);
            }
        } else s->in_service = 0;
        return OK;
    }
    if (!store && offset >= 0x100 && offset < 0x280 && !(offset & 15)) {
        if (s->smp) {
            unsigned idx = (offset >> 4) & 7;
            if (offset < 0x180) *value = s->lapic_isr[idx];
            else if (offset < 0x200) *value = 0;
            else *value = __atomic_load_n(&s->smp->vcpu[s->apic_id].irr[idx], __ATOMIC_ACQUIRE);
        } else {
            unsigned vector = offset < 0x180 ? s->in_service : offset >= 0x200 ? s->pending : 0;
            *value = vector && vector / 32 == (offset >> 4 & 7) ? 1u << (vector & 31) : 0;
        }
        return OK;
    }
    if (offset == 0x310) {
        if (store) s->icr_hi = (uint32_t)*value;
        else *value = s->icr_hi;
        return OK;
    }
    if (offset == 0x300) {
        if (!store) {
            *value = s->icr_lo & ~(1u << 12);
            return OK;
        }
        s->icr_lo = (uint32_t)*value;
        if (s->smp) {
            unsigned vec = s->icr_lo & 255u;
            unsigned mode = (s->icr_lo >> 8) & 7u;
            bool logical = ((s->icr_lo >> 11) & 1u) != 0;
            bool level = ((s->icr_lo >> 14) & 1u) != 0;
            unsigned sh = (s->icr_lo >> 18) & 3u;
            unsigned dest = s->icr_hi >> 24;
            unsigned targets = smp_resolve_dest(s->smp, s->apic_id, dest, logical, sh);
            for (unsigned c = 0; c < s->smp->ncpu; c++) {
                if (!(targets & (1u << c))) continue;
                if (mode == 0 || mode == 1) x86_smp_raise_irq(s->smp, c, (uint8_t)vec);
                else if (mode == 4) x86_smp_raise_nmi(s->smp, c);
                else if (mode == 5 && (level || !((s->icr_lo >> 15) & 1u))) x86_smp_send_init(s->smp, c);
                else if (mode == 6) x86_smp_send_sipi(s->smp, c, (uint8_t)vec);
            }
        }
        return OK;
    }
    uint32_t *slot;
    if (offset == 0x80) slot = &s->tpr;
    else if (offset == 0xd0) slot = &s->ldr;
    else if (offset == 0xe0) slot = &s->dfr;
    else if (offset == 0x280) {
        // Error Status Register: accept writes (clear) and return 0 on reads.
        if (!store) *value = 0;
        return OK;
    }
    else if (offset == 0xf0) slot = &s->svr;
    else if (offset >= 0x320 && offset <= 0x370 && !(offset & 15))
        slot = &s->lvt[(offset - 0x320) >> 4];
    else return fault(X86_FALLBACK, va, 0);
    if (store) {
        *slot = (uint32_t)*value;
        if (s->smp) {
            if (offset == 0xd0) __atomic_store_n(&s->smp->ldr[s->apic_id], *slot, __ATOMIC_RELEASE);
            else if (offset == 0xe0) __atomic_store_n(&s->smp->dfr[s->apic_id], *slot, __ATOMIC_RELEASE);
            else if (offset == 0xf0) __atomic_store_n(&s->smp->svr[s->apic_id], *slot, __ATOMIC_RELEASE);
        }
    } else *value = *slot;
    return OK;
}

// A guest store to any alias of a monitored cache line disarms the wait.
static void snoop(X86System *s, uint64_t physical, unsigned bytes)
{
    if (s->smp) {
        x86_smp_snoop(s->smp, physical, bytes);
        x86_smp_notify_write(s->smp, s->apic_id, physical, bytes);
        return;
    }
    if (s->monitor_armed && physical < s->monitored_line + 64 &&
        physical + bytes > s->monitored_line) s->monitor_armed = false;
}

static bool user_mode(const X86System *s)
{
    return (s->segment[1] & 3) == 3;
}

bool x86_block_device_access(X86Memory *mem, X86System *s, uint64_t va, unsigned bytes, uint64_t *value, bool store)
{
    if (!(s->cr0&PG) || user_mode(s) || (bytes!=4 && bytes!=8) || (va&(bytes-1))) return false;
    Decode d={.mem=mem,.cpu=s,.pc=s->frame.rip};
    if (!store) *value=0;
    return device(&d,va,bytes,value,store).status==STEP_OK;
}

// Cache the page-table path, never guest bytes or host pointers. Recheck
// all entries on every hit, including accessed and dirty bits. This also
// handles recursive page tables, DMA edits and re-use of a CPU thread.
#ifdef PT_XNU_PROFILE
_Thread_local X86Retry x86_retry;
_Thread_local uint64_t x86_changed, x86_refilled;
_Thread_local uint64_t x86_f7_u32[2][8];
#endif

// The physical pages one precise step resolved for writing. Every paged
// store goes through lookup() or x86_operand(), so with the log armed the
// translator learns which pages an interpreted instruction may have changed
// and need not discard every translation (x86_dbt_precise_step).
static _Thread_local struct {
    bool armed, overflow;
    unsigned count;
    uint64_t pfn[X86_STEP_WRITES];
} step_writes;

static inline void note_write(uint64_t physical)
{
    if (__builtin_expect(!step_writes.armed,1)) return;
    uint64_t pfn=physical>>12;
    for (unsigned i=0;i<step_writes.count;i++) if (step_writes.pfn[i]==pfn) return;
    if (step_writes.count==X86_STEP_WRITES) step_writes.overflow=true;
    else step_writes.pfn[step_writes.count++]=pfn;
}

static inline void note_operand(const X86Operand *o, unsigned bytes)
{
    if (o->status!=X86_MAPPED) return;
    note_write(o->physical[0]);
    if (o->first_bytes<bytes) note_write(o->physical[1]);
}

void x86_step_writes_begin(void)
{
    step_writes.armed=true;
    step_writes.overflow=false;
    step_writes.count=0;
}

bool x86_step_writes_end(const uint64_t **pfn, unsigned *count)
{
    bool complete=step_writes.armed && !step_writes.overflow;
    step_writes.armed=false;
    *pfn=step_writes.pfn;
    *count=step_writes.count;
    return complete;
}

static inline X86Walk lookup_walk(X86Memory *mem, uint64_t va, X86Access kind, bool user, bool hit_only, const X86Path **trace);

static inline X86Walk lookup(X86Memory *mem, uint64_t va, X86Access kind, bool user, bool hit_only, const X86Path **trace)
{
    X86Walk w=lookup_walk(mem,va,kind,user,hit_only,trace);
    if (kind==X86_WRITE && w.status==X86_MAPPED) note_write(w.physical);
    return w;
}

static inline X86Walk lookup_walk(X86Memory *mem, uint64_t va, X86Access kind, bool user, bool hit_only, const X86Path **trace)
{
    typedef struct {
        uint64_t tag, root, expected[4];
        size_t bytes;
        X86Path path;
        X86Walk mapping;
    } Translation;
    static _Thread_local Translation cache[3][256];
    uint64_t tag = (va & ~UINT64_C(4095)) | (kind<<1) | user;
    Translation *t = &cache[kind][(va>>12) & 255];
    if (t->bytes == mem->size && t->tag == tag && t->root == mem->cr3) {
        // Compare all four saved entries independently on ordinary 4 KiB
        // mappings. No cached pointer or permission survives a table edit.
        uint64_t mismatch=0;
        if (t->path.count==4) {
            for (unsigned i=0;i<4;i++) {
                uint64_t actual;
                memcpy(&actual,mem->ram+t->path.slots[i],8);
                mismatch|=actual^t->expected[i];
            }
        } else {
            for (unsigned i=0;i<t->path.count;i++) {
                uint64_t actual;
                memcpy(&actual,mem->ram+t->path.slots[i],8);
                mismatch|=actual^t->expected[i];
            }
        }
        if (!mismatch) {
            if (trace) *trace=&t->path;
            X86Walk w = t->mapping;
            w.physical |= va&4095;
            return w;
        }
#ifdef PT_XNU_PROFILE
        if (hit_only && kind!=X86_FETCH) ++x86_changed;
#endif
    }
    // A walk can set A/D bits on a page aliasing the instruction stream.
    // Re-resolve both displaced and changed data mappings from the root.
    // A matching tag with stale entries otherwise fails every subsequent
    // access until eviction. Never trust the old frame or mutate A/D here.
    // Keep the previous entry on failure. String paths use separate banks.
    X86Walk w;
    if (hit_only && kind!=X86_FETCH) {
        X86Path path;
        w=x86_walk_ready(mem,va,kind,user,&path);
        if (w.status==X86_MAPPED) {
#ifdef PT_XNU_PROFILE
            if (t->bytes==mem->size && t->root==mem->cr3 && t->tag==tag) ++x86_refilled;
#endif
            t->path=path;
            goto publish;
        }
    }
    if (hit_only) {
#ifdef PT_XNU_PROFILE
        x86_retry=t->bytes!=mem->size ? RETRY_EMPTY :
                  t->root!=mem->cr3 ? RETRY_ROOT :
                  t->tag!=tag ? RETRY_INDEX : RETRY_CHANGED;
#endif
        return (X86Walk){.status=X86_FALLBACK};
    }
    t->bytes=0;
    w = x86_walk_traced(mem,va,kind,user,&t->path);
    if (w.status == X86_MAPPED) {
publish:
        for (unsigned i=0; i<t->path.count; ++i)
            memcpy(t->expected+i,mem->ram+t->path.slots[i],8);
        t->mapping = w;
        t->mapping.physical &= ~UINT64_C(4095);
        t->tag = tag;
        t->root = mem->cr3;
        t->bytes = mem->size;
        if (trace) *trace=&t->path;
    }
    return w;
}

static inline X86Walk translated(X86Memory *mem, uint64_t va, X86Access kind, bool user)
{
    return lookup(mem,va,kind,user,false,NULL);
}

static unsigned smp_ioapic_target(X86SMP *p, uint32_t route_lo, uint32_t route_hi);
static unsigned smp_deliverable_vector(const X86System *next);

static bool smp_bus_needs_poll(const X86System *s)
{
    if (!s->bus) return false;
    uint32_t lines = __atomic_load_n(&s->bus->levels, __ATOMIC_ACQUIRE) & 0xffffffu;
    if (!lines) return false;
    X86SMP *p = s->smp;
    while (lines) {
        unsigned pin = (unsigned)__builtin_ctz(lines);
        lines &= lines - 1;
        uint32_t route = __atomic_load_n(&p->routes[2 * pin], __ATOMIC_RELAXED);
        if (route & 0x10000u) continue;
        unsigned vec = route & 255u;
        if (vec < 16) continue;
        uint32_t route_hi = __atomic_load_n(&p->routes[2 * pin + 1], __ATOMIC_RELAXED);
        unsigned target = smp_ioapic_target(p, route, route_hi);
        uint32_t bit = 1u << (vec & 31);
        uint32_t irr = __atomic_load_n(&p->vcpu[target].irr[vec >> 5], __ATOMIC_RELAXED);
        uint32_t isr = __atomic_load_n(&p->vcpu[target].isr[vec >> 5], __ATOMIC_RELAXED);
        if (!((irr | isr) & bit)) return true;
    }
    return false;
}

unsigned x86_block_budget(const X86System *s, unsigned limit)
{
    // XNU starts in a flat protected-mode bootstrap. Recheck the mode
    // after every instruction until paging and long mode are both live.
    if (s->real_mode) return 0;
    bool boot=!s->code64 && !user_mode(s);
    if (boot && !(s->cr0&1)) return 0;
    if (boot && limit>1) limit=1;
    if (s->smp) {
        X86SMPVCPU *v=&s->smp->vcpu[s->apic_id];
        if (!boot && (!(s->cr0&PG) || (!s->code64 && !(s->efer&LMA)))) return 0;
        if (__atomic_load_n(&s->smp->stop,__ATOMIC_ACQUIRE) ||
            __atomic_load_n(&v->code_flush_req,__ATOMIC_ACQUIRE)) return 0;
        if (__atomic_load_n(&v->pending_any,__ATOMIC_ACQUIRE) && smp_deliverable_vector(s)) return 0;
        if (smp_bus_needs_poll(s)) return 0;
        if (s->shadow && limit>1) limit=1;
        uint64_t now=x86_smp_now_ticks(s->smp);
        if (s->deadline && s->deadline<=now) return 0;
        unsigned timer=0;
        uint64_t until=next_hpet(s,&timer);
        if (until && until<=now) return 0;
        // Keep SMP DBT slices bounded so cross-vCPU timers & IPIs stay responsive.
        if (limit>131072) limit=131072;
        return limit;
    }
    if ((!boot && (!(s->cr0&PG) || (!s->code64 && !(s->efer&LMA)))) ||
        (!s->pending && !s->in_service && s->bus && s->bus->levels) ||
        (!s->shadow && (s->frame.rflags&512) && !s->in_service && (s->pending>>4)>((s->tpr>>4)&15)))
        return 0;
    if (s->shadow && limit>1) limit=1;
    unsigned timer=0;
    // While an IRQ is masked the reference CPU leaves it latched. No
    // instruction can unmask it without ending the translated slice.
    uint64_t until=s->hpet_enabled && !s->pending ? next_hpet(s,&timer) : 0;
    if (s->deadline && (!until || s->deadline<until)) until=s->deadline;
    if (!until) return limit;
    if (until<=s->ticks) return 0;
    return until-s->ticks < limit ? (unsigned)(until-s->ticks) : limit;
}

const uint8_t *x86_block_code(X86Memory *mem, const X86System *s, const X86Path **path)
{
    if (!(s->cr0&PG)) {
        if (path) *path=NULL;
        return s->frame.rip<mem->size ? mem->ram+s->frame.rip : NULL;
    }
    X86Walk w=lookup(mem,s->frame.rip,X86_FETCH,user_mode(s),false,path);
    return w.status==X86_MAPPED ? mem->ram+w.physical : NULL;
}

static inline uint8_t *block_ram(X86Memory *mem, const X86System *s, uint64_t va, unsigned size, bool store, const X86Path **path)
{
    if (size>16 || (va&4095)>4096-size) {
#ifdef PT_XNU_PROFILE
        x86_retry=RETRY_SPLIT;
#endif
        return NULL;
    }
    if (!(s->cr0&PG)) return va<mem->size && size<=mem->size-va ? mem->ram+va : NULL;
    // Only the one-instruction boot path can populate A/D bits here.
    // It discards all cached fetch and operand mappings immediately.
    bool boot=!s->code64 && !user_mode(s);
    X86Walk w=lookup(mem,va,store ? X86_WRITE : X86_READ,user_mode(s),!boot,path);
    return w.status==X86_MAPPED ? mem->ram+w.physical : NULL;
}

uint8_t *x86_block_ram(X86Memory *mem, const X86System *s, uint64_t va, unsigned size, bool store)
{
    return block_ram(mem,s,va,size,store,NULL);
}

uint8_t *x86_block_store(X86Memory *mem, const X86System *s, uint64_t va, unsigned size, bool *stable)
{
    const X86Path *path=NULL;
    uint8_t *p=block_ram(mem,s,va,size,true,&path);
    *stable=false;
    if (p && path && path->count==4) {
        // A write to a table describing this same page could revoke the
        // mapping, change the frame, or clear A/D before the next store.
        uint64_t dest=(p-mem->ram)>>12;
        *stable=dest!=(path->slots[0]>>12) && dest!=(path->slots[1]>>12) &&
                dest!=(path->slots[2]>>12) && dest!=(path->slots[3]>>12);
    }
    return p;
}

// A forward string loop may only run while all three translations remain
// invariant. Reject writes to the code or any of their page-table pages.
// Caller caps the byte count at both page boundaries and the event budget.
bool x86_string_pages(X86Memory *mem, const X86System *s, uint8_t **dst, const uint8_t **src)
{
    const X86Path *paths[3];
    bool user=user_mode(s);
    const uint64_t *g=s->frame.gpr;
    X86Walk code=lookup(mem,s->frame.rip,X86_FETCH,user,true,&paths[0]);
    X86Walk out=lookup(mem,s->code64 ? g[DI] : (uint32_t)g[DI],X86_WRITE,user,true,&paths[1]);
    if (code.status!=X86_MAPPED || out.status!=X86_MAPPED ||
        (code.physical>>12)==(out.physical>>12)) return false;
    if (src) {
        X86Walk in=lookup(mem,s->code64 ? g[SI] : (uint32_t)g[SI],X86_READ,user,true,&paths[2]);
        if (in.status!=X86_MAPPED) return false;
        *src=mem->ram+in.physical;
    }
    for (unsigned j=0;j<(src ? 3u : 2u);j++)
        for (unsigned k=0;k<paths[j]->count;k++)
            if ((paths[j]->slots[k]>>12)==(out.physical>>12)) return false;
    *dst=mem->ram+out.physical;
    return true;
}

static X86Step data(Decode *d, uint64_t va, unsigned bytes, uint64_t *value, bool store)
{
    X86Memory *mem = d->mem;
    if (!store)
        *value = 0;
    X86Operand m = { .first_bytes = bytes, .physical = {va} };
    if (d->cpu->cr0 & PG) {
        X86Access kind = store ? X86_WRITE : X86_READ;
        if ((va & 4095) <= 4096-bytes) {
            X86Walk w = translated(mem,va,kind,user_mode(d->cpu));
            m.status = w.status;
            m.error = w.error;
            m.physical[0] = w.physical;
            m.fault_address = va;
        } else {
            m = x86_operand(mem, va, bytes, kind, user_mode(d->cpu));
            if (store) note_operand(&m,bytes);
        }
        if (d->scalar && m.status == X86_FALLBACK)
            return (X86Step){.status=STEP_REDISPATCH};
#ifdef PT_XNU_PRIMARY
        X86Bus *video=d->cpu->bus;
        if (m.status==X86_FALLBACK && video && video->video && (va&4095)<=4096-bytes) {
            X86Walk w=x86_video_walk(mem,va,kind,user_mode(d->cpu));
            if (w.status==X86_MAPPED) {
                if (d->cpu->smp) os_unfair_lock_lock(&d->cpu->smp->platform_lock);
                bool ok=video->video(video,w.physical,value,bytes,store);
                if (d->cpu->smp) os_unfair_lock_unlock(&d->cpu->smp->platform_lock);
                if (ok) return OK;
            }
        }
#endif
#ifdef PT_XNU_PRIMARY
        if (m.status==X86_FALLBACK && video && video->video && (va&4095)>4096-bytes) {
            // An access across two pages of video memory, a byte at a time:
            // waking from sleep, the X1000 driver copies its saved memory
            // back from an odd address.
            uint64_t whole=store ? *value : 0;
            unsigned k=0;
            for (;k<bytes;k++) {
                X86Walk w=x86_video_walk(mem,va+k,kind,user_mode(d->cpu));
                if (w.status!=X86_MAPPED) break;
                uint64_t byte=(whole>>(8*k))&255;
                if (d->cpu->smp) os_unfair_lock_lock(&d->cpu->smp->platform_lock);
                bool ok=video->video(video,w.physical,&byte,1,store);
                if (d->cpu->smp) os_unfair_lock_unlock(&d->cpu->smp->platform_lock);
                if (!ok) break;
                if (!store) whole|=(byte&255)<<(8*k);
            }
            // Nothing is undone on a failure part way: both pages belong to
            // one device mapping, so the first byte decides.
            if (k==bytes) {
                if (!store) *value=whole;
                return OK;
            }
        }
#endif
        if (!user_mode(d->cpu) && m.status == X86_FALLBACK && !store && (va & 4095) <= 4096 - bytes) {
            X86Walk w = x86_firmware_read(mem, va);
            if (w.status == X86_MAPPED) {
                memcpy(value, mem->ram + w.physical, bytes);
                return OK;
            }
        }
        if (!user_mode(d->cpu) && m.status == X86_FALLBACK && store && (va & 4095) <= 4096 - bytes) {
            // XNU stores its waking vector in the FACS through the uncached
            // mapping it reads ACPI tables with. Without this the store
            // never completes and the sleeping system stays there.
            X86Walk w = x86_firmware_write(mem, va);
            if (w.status == X86_MAPPED && w.physical >= X86_FACS && w.physical + bytes <= X86_FACS + 64) {
                memcpy(mem->ram + w.physical, value, bytes);
                return OK;
            }
        }
        if (!user_mode(d->cpu) && m.status == X86_FALLBACK &&
            bytes < 4 && (va & 3) <= 4-bytes) {
            // IOMemoryDescriptor::readBytes copies LAPIC registers a byte at a time.
            uint64_t aligned = va & ~UINT64_C(3);
            X86Walk w = x86_device_walk(mem,aligned,kind);
            if (w.status == X86_MAPPED && (w.physical >> 12) == 0xfee00) {
                if (store) {
                    if (w.physical != 0xfee000d0 && w.physical != 0xfee000e0)
                        return fault(X86_FALLBACK,va,0);
                    uint64_t old = 0;
                    TRY(device(d,aligned,4,&old,false));
                    unsigned shift = (va&3)*8;
                    uint64_t mask = width_mask(bytes)<<shift;
                    old = (old & ~mask) | ((*value << shift) & mask);
                    return device(d,aligned,4,&old,true);
                }
                TRY(device(d,aligned,4,value,false));
                *value = (*value >> ((va&3)*8)) & width_mask(bytes);
                return OK;
            }
            // PCI index/data ports accept narrow accesses. Preserve the byte
            // lane and width, with write permission checked by the walk.
            X86Bus *bus=d->cpu->bus;
            if (w.status==X86_MAPPED && bus && bus->mmio) {
                if (d->cpu->smp) os_unfair_lock_lock(&d->cpu->smp->platform_lock);
                bool ok=bus->mmio(bus,mem,w.physical+(va&3),bytes,value,store);
                if (d->cpu->smp) os_unfair_lock_unlock(&d->cpu->smp->platform_lock);
                if (ok) return OK;
            }
        }
        if (!user_mode(d->cpu) && m.status == X86_FALLBACK && (bytes == 4 || bytes == 8) && !(va & (bytes-1)))
            return device(d, va, bytes, value, store);
        if (m.status != X86_MAPPED)
            return fault(m.status, m.fault_address, m.error);
    } else if (va >= mem->size || bytes > mem->size - va) {
        return fault(X86_FALLBACK, va, 0);
    }
    for (unsigned i = 0, offset = 0; offset < bytes; i++) {
        uint8_t *ram = mem->ram + m.physical[i], *part = (uint8_t *)value + offset;
        unsigned count = i ? bytes - offset : m.first_bytes;
        if (store) {
            if (d->cpu->smp) __atomic_thread_fence(__ATOMIC_RELEASE);
            snoop(d->cpu, m.physical[i], count);
            memcpy(ram, part, count);
            if (d->cpu->smp) x86_smp_notify_write_pfn(d->cpu->smp, d->cpu->apic_id, m.physical[i] >> 12);
        } else {
            memcpy(part, ram, count);
            if (d->cpu->smp) __atomic_thread_fence(__ATOMIC_ACQUIRE);
        }
        offset += count;
    }
    return OK;
}

X86Step x86_block_data(X86System *s,X86Memory *mem,uint64_t va,unsigned w,uint64_t *v,bool store)
{
    Decode d={.mem=mem,.cpu=s,.pc=s->frame.rip};
    if (w!=1 && w!=2 && w!=4 && w!=8) STOP;
    return data(&d,va,w,v,store);
}

static X86Step fetch(Decode *d, unsigned bytes, uint64_t *v)
{
    X86System *s = d->cpu;
    if (d->length + bytes > 15)
        STOP;
    *v = 0;
    for (unsigned i = 0; i < bytes; ++i) {
        // Fetch is sequential within one decode only. Never carry a
        // translation past a page crossing or instruction boundary.
        uint64_t linear = s->real_mode ? (s->cs_base + (uint16_t)d->pc) : d->pc;
        unsigned offset = linear & 4095;
        if (!d->fetch_page || !offset) {
            uint64_t pa = linear;
            if (s->cr0 & PG) {
                X86Walk w = translated(d->mem, linear, X86_FETCH, user_mode(s));
                if (w.status != X86_MAPPED)
                    return fault(w.status, linear, w.error);
                pa = w.physical;
            }
            if (pa >= d->mem->size)
                return fault(X86_FALLBACK, linear, 0);
            d->fetch_page = d->mem->ram + (pa - offset);
        }
        *v |= (uint64_t)d->fetch_page[offset] << (i * 8);
        d->pc = s->real_mode ? (uint16_t)(d->pc + 1) : (d->pc + 1);
        d->length++;
    }
    return OK;
}

static uint64_t narrow(Decode *d, uint64_t a)
{
    return d->cpu->code64 ? a : d->cpu->real_mode ? (uint16_t)a : (uint32_t)a;
}

static X86Step modrm(Decode *d, unsigned m, Operand *out)
{
    unsigned mod = m >> 6, base = m & 7;
    *out = (Operand){ .reg = base + ((d->rex & 1) << 3) };
    if (mod == 3)
        return OK;
    out->memory = true;
    uint64_t *g = d->cpu->frame.gpr, b;
    if (d->cpu->real_mode && !d->addr32) {
        if (!mod && base == 6) {
            TRY(fetch(d, 2, &b));
            out->base = b;
            return OK;
        }
        static const int8_t r1[8] = { BX, BX, BP, BP, SI, DI, BP, BX };
        static const int8_t r2[8] = { SI, DI, SI, DI, -1, -1, -1, -1 };
        uint16_t addr = (uint16_t)g[r1[base]];
        if (r2[base] >= 0) addr += (uint16_t)g[r2[base]];
        if (mod == 1) { TRY(fetch(d, 1, &b)); addr += (int8_t)b; }
        else if (mod == 2) { TRY(fetch(d, 2, &b)); addr += (uint16_t)b; }
        out->base = addr;
        return OK;
    }
    bool sib = base == 4;
    if (sib) {
        TRY(fetch(d, 1, &b));
        unsigned index = ((b >> 3) & 7) + ((d->rex & 2) << 2);
        if (index != 4)
            out->base = g[index] << (b >> 6);
        base = b & 7;
    }
    if (!mod && base == 5)
        out->relative = !sib && d->cpu->code64;
    else
        out->base += g[base + ((d->rex & 1) << 3)];
    if (mod == 1) {
        TRY(fetch(d, 1, &b));
        out->base += (int8_t)b;
    } else if (mod == 2 || (!mod && base == 5)) {
        TRY(fetch(d, 4, &b));
        out->base += (int32_t)b;
    }
    return OK;
}

// RIP-relative addressing includes any immediate following the ModRM.
static uint64_t address(Decode *d, Operand o)
{
    uint64_t a = o.base + (o.relative ? d->pc : 0);
    if (d->cpu->real_mode)
        return (d->addr32 ? (uint32_t)a : (uint16_t)a) + (d->cs_override ? d->cpu->cs_base : 0);
    return d->addr32 ? (uint32_t)a : narrow(d, a);
}

static X86Step access_op(Decode *d, Operand o, unsigned bytes, uint64_t *v, bool store)
{
    if (o.memory)
        return data(d, address(d, o) + (d->gs ? d->cpu->gs_base : 0), bytes, v, store);
    bool high = bytes == 1 && !d->rex && o.reg >= 4 && o.reg < 8;
    uint64_t *r = &d->cpu->frame.gpr[high ? o.reg - 4 : o.reg];
    unsigned shift = high ? 8 : 0;
    uint64_t mask = width_mask(bytes);
    if (!store)
        *v = (*r >> shift) & mask;
    else
        *r = (bytes >= 4 ? 0 : *r & ~(mask << shift)) | ((*v & mask) << shift);
    return OK;
}

static X86Step push(Decode *d, uint64_t v)
{
    unsigned n = d->cpu->code64 ? 8 : 4;
    uint64_t *sp = &d->cpu->frame.gpr[SP], next = narrow(d, *sp - n);
    TRY(data(d, next, n, &v, true));
    *sp = next;
    return OK;
}

static X86Step pop(Decode *d, uint64_t *v)
{
    unsigned n = d->cpu->code64 ? 8 : 4;
    uint64_t *sp = &d->cpu->frame.gpr[SP];
    TRY(data(d, narrow(d, *sp), n, v, false));
    *sp = narrow(d, *sp + n);
    return OK;
}

static bool canonical(uint64_t v)
{
    return !(v >> 47) || (v >> 47) == 0x1ffff;
}

static X86Step branch(Decode *d, uint64_t target, bool call)
{
    if (d->cpu->code64 && !canonical(target))
        return fault(X86_NONCANONICAL, target, 0);
    if (call)
        TRY(push(d, d->pc));
    d->pc = narrow(d, target);
    return OK;
}

// The privilege transition reads the descriptor tables as supervisor.
// Supported code segments are flat 64-bit or flat compatibility mode.
static X86Step return_user(Decode *d, uint16_t cs, uint16_t ss)
{
    X86System *s = d->cpu;
    uint64_t code, stack;
    if ((cs & 7) != 3 || (ss & 7) != 3 || cs+4 > s->gdt_limit || ss+4 > s->gdt_limit)
        STOP;
    TRY(data(d, s->gdt + cs-3, 8, &code, false));
    TRY(data(d, s->gdt + ss-3, 8, &stack, false));
    if (((code >> 40) & 0xfe) != 0xfa || ((stack >> 40) & 0xfe) != 0xf2 ||
        ((code | stack) & UINT64_C(0xff0000ffffff0000))) STOP;
    unsigned mode = (code >> 53) & 3;
    if (mode != 1 && mode != 2) STOP;
    s->code64 = mode == 1;
    s->segment[1] = cs;
    s->segment[2] = ss;
    return OK;
}

static X86Step kernel_stack(Decode *d, uint64_t *sp)
{
    X86System *s = d->cpu;
    if (!s->tr || (s->tr & 7) || s->tr+15 > s->gdt_limit) STOP;
    uint64_t lo, hi;
    TRY(data(d, s->gdt + s->tr, 8, &lo, false));
    TRY(data(d, s->gdt + s->tr + 8, 8, &hi, false));
    if (hi >> 32 || ((lo >> 40) & 0x9f) != 0x8b || (lo & 65535) < 11) STOP;
    uint64_t base = (hi << 32) | ((lo >> 32) & 0xff000000) | ((lo >> 16) & 0xffffff);
    if (!canonical(base)) STOP;
    TRY(data(d, base + 4, 8, sp, false));
    if (!canonical(*sp)) STOP;
    return OK;
}

// Descriptor fetches are implicit supervisor reads, even for a user MOV.
// Its explicit memory operand still goes through data() at the caller's CPL.
static X86Step segment_descriptor(Decode *d, uint64_t va, uint64_t *desc)
{
    X86System *s=d->cpu;
    if (!user_mode(s)) return data(d,va,8,desc,false);
    if (!x86_peek(d->mem,va,desc,8,false)) STOP;
    return OK;
}

static X86Step segment(Decode *d, unsigned which, uint16_t selector)
{
    X86System *s = d->cpu;
    uint64_t desc;
    if (!selector && which != 1 && which != 2) {
        s->segment[which] = 0;
        if (which == 5) s->gs_base = 0;
        return OK;
    }
    if (!selector && which == 2 && s->code64 && !(s->segment[1] & 3)) {
        // A null SS is legal in 64-bit kernel code. XNU saves one before
        // sleep when the interrupted context had it, and restores it.
        s->segment[2] = 0;
        s->shadow = true;
        return OK;
    }
    // Snow Leopard's 32-bit context restore reloads SS, DS, ES, FS and GS.
    // Never fall through to the ring-zero segment path from user code.
    if (user_mode(s) && (which==1 || (selector&3)!=3)) STOP;
    if ((selector & 3)==3 && which!=1 && (which!=2 || user_mode(s))) {
        uint64_t table = s->gdt;
        unsigned limit = s->gdt_limit;
        if (selector&4) {
            if (!s->ldt || (s->ldt&7) || s->ldt+15>s->gdt_limit) STOP;
            uint64_t lo,hi;
            TRY(segment_descriptor(d,s->gdt+s->ldt,&lo));
            TRY(segment_descriptor(d,s->gdt+s->ldt+8,&hi));
            if (((lo>>40)&0x9f)!=0x82 || hi>>32) STOP;
            table=(hi<<32)|((lo>>32)&0xff000000)|((lo>>16)&0xffffff);
            limit=lo&65535;
        }
        unsigned offset=selector&~7u;
        if (offset+7>limit) STOP;
        TRY(segment_descriptor(d,table+offset,&desc));
        if (((desc>>40)&0xfe)!=0xf2) STOP;
        uint64_t base=((desc>>32)&0xff000000)|((desc>>16)&0xffffff);
        if (which!=5 && base) STOP;
        if (which==2) s->shadow=true;
        if (which==5) s->gs_base=base;
        s->segment[which]=selector;
        return OK;
    }
    if ((selector & 7) || selector + 7 > s->gdt_limit)
        STOP;
    TRY(data(d, s->gdt + selector, 8, &desc, false));
    unsigned attr = (desc >> 40) & 255;
    if ((attr & 0xfe) != (which == 1 ? 0x9a : 0x92) ||
        (desc & UINT64_C(0xff0000ffffff0000)))
        STOP;
    if (which == 1) {
        unsigned flags = (desc >> 53) & 3;
        if ((s->efer & LMA) && flags == 1) {
            s->code64 = true;
            s->real_mode = false;
        } else if (!(s->efer & LMA) && flags == 2) {
            s->code64 = false;
            s->real_mode = false;
        } else STOP;
    } else if (((desc >> 53) & 7) != 6) {
        STOP;
    }
    if (!(attr & 1)) {
        uint64_t accessed = attr | 1;
        TRY(data(d, s->gdt + selector + 5, 1, &accessed, true));
    }
    if (which == 2) s->shadow = true;
    s->segment[which] = selector;
    if (which == 5) s->gs_base = 0;
    return OK;
}

// Guest ticks the single-CPU deterministic clock jumped over while idle.
uint64_t x86_idle_skipped_ticks;
unsigned x86_sleep_requests;
static bool x86_sleep_woke;

static X86Step idle(Decode *d, bool break_masked, bool mwait)
{
    X86System *s = d->cpu;
    if (!(s->frame.rflags & 512) && !break_masked) {
        // HLT with interrupts off on the second processor: XNU parks it
        // this way before sleep. Only INIT and SIPI bring it back, and its
        // owner looks for those each time this returns.
        if (!s->smp || !s->apic_id) STOP;
        x86_smp_wait(s->smp, s->apic_id, 0, false);
        s->ticks = x86_smp_now_ticks(s->smp);
        ++s->idle_waits;
        d->pc = s->frame.rip; // stay on the HLT
        return OK;
    }
    if (s->smp) {
        uint64_t wake = 0;
        if (!(s->lvt[0] & 65536) && ((s->lvt[0] >> 4) & 15) > ((s->tpr >> 4) & 15))
            wake = s->deadline;
        unsigned timer = 0;
        uint64_t when = next_hpet(s, &timer);
        if (when && (!wake || when < wake)) wake = when;
        x86_smp_wait(s->smp, s->apic_id, wake, break_masked);
        s->ticks = x86_smp_now_ticks(s->smp);
        ++s->idle_waits;
        return OK;
    }
    if (!s->pending) {
        if (!(s->svr & 256) || s->in_service) STOP;
        uint64_t wake = 0;
        if (!(s->lvt[0] & 65536) && ((s->lvt[0] >> 4) & 15) > ((s->tpr >> 4) & 15))
            wake = s->deadline;
        unsigned timer = 0;
        uint64_t when = next_hpet(s, &timer);
        if (when && (!wake || when < wake)) wake = when;
        if (wake <= s->ticks) STOP;
        enum { HOLD_NS = 50000, HOLD_TICKS = 2 * HOLD_NS };
        if (s->idle_hold && wake - 1 - s->ticks > HOLD_TICKS && s->idle_hold(s->idle_hold_ctx)) {
            // The guest wakes without an interrupt, finds nothing to do
            // and idles again: its idle loop allows for that.
            struct timespec nap = { 0, HOLD_NS };
            nanosleep(&nap, NULL);
            s->ticks += HOLD_TICKS;
            ++s->idle_waits;
            return OK;
        }
        // Delivery still observes IF, routing and TPR.
        // The desktop runner paces idle steps against the host. Return
        // regularly to poll USB even if the next LAPIC timer is far away.
        // MWAIT permits a spurious return. HLT must wait for an interrupt.
        if (mwait && s->idle_quantum && wake-s->ticks>s->idle_quantum)
            wake=s->ticks+s->idle_quantum;
        x86_idle_skipped_ticks += wake - 1 - s->ticks;
        s->ticks = wake - 1;
    }
    ++s->idle_waits;
    return OK;
}

static X86Step model_register(X86System *s, unsigned op)
{
    uint64_t *g=s->frame.gpr,v;
    uint64_t *slot;
    switch ((uint32_t)g[CX]) {
    case 0x10: // IA32_TSC
        if (!s->smp) STOP;
        if (op == 0x32) {
            uint64_t t = x86_smp_now_ticks(s->smp);
            g[AX] = (uint32_t)t;
            g[DX] = t >> 32;
        }
        return OK;
    case 0x1b: // IA32_APIC_BASE, enabled BSP (apic_id==0) or AP
        if (op == 0x32) {
            g[AX] = 0xfee00800u | (s->apic_id == 0 ? 0x100u : 0u);
            g[DX] = 0;
            return OK;
        }
        if (s->smp && ((((g[DX] << 32) | (uint32_t)g[AX]) & ~UINT64_C(0xfff)) == 0xfee00000ull))
            return OK;
        STOP;
    case 0x198: // PERF_STATUS, 20x the 100 MHz platform bus
        if (op != 0x32) STOP;
        g[AX] = 20 << 8;
        g[DX] = 20 << 8;
        return OK;
    case 0x8b: // No microcode update has been loaded on this CPU.
        if (op == 0x32) g[AX] = g[DX] = 0;
        else if ((uint32_t)g[AX] || (uint32_t)g[DX]) STOP;
        return OK;
    case 0x174: case 0x175: case 0x176:
        slot = &s->sysenter[(uint32_t)g[CX] - 0x174]; break;
    case 0xc0000081: slot = &s->star; break;
    case 0xc0000082: slot = &s->lstar; break;
    case 0xc0000083: slot = &s->cstar; break;
    case 0xc0000084: slot = &s->sfmask; break;
    case 0xc0000080: slot = &s->efer; break;
    case 0xc0000101: slot = &s->gs_base; break;
    case 0xc0000102: slot = &s->kernel_gs_base; break;
    default: STOP;
    }
    if (op == 0x32) {
        g[AX] = (uint32_t)*slot;
        g[DX] = *slot >> 32;
    } else {
        v = (g[DX] << 32) | (uint32_t)g[AX];
        if (slot == &s->efer) {
            if ((v & ~(uint64_t)(LME | LMA | NXE | 1)) ||
                ((s->cr0 & PG) && ((v ^ *slot) & LME)))
                STOP;
            v = (v & ~(uint64_t)LMA) | (*slot & LMA);
        } else if (slot != &s->star && slot != &s->sfmask && !canonical(v)) STOP;
        *slot = v;
    }
    return OK;
}

bool x86_block_msr(X86System *s, unsigned op)
{
    return !user_mode(s) && (op==0x30 || op==0x32) && !model_register(s,op).status;
}

static X86Step load_selector(Decode *d, unsigned field, uint64_t v)
{
    X86System *s=d->cpu;
    uint64_t base;
    if (!v && field == 2) {
        s->ldt = 0;
        return OK;
    }
    if (!v || (v & 7) || v + 15 > s->gdt_limit) STOP;
    uint64_t lo, hi;
    TRY(data(d, s->gdt + v, 8, &lo, false));
    TRY(data(d, s->gdt + v + 8, 8, &hi, false));
    unsigned attr = (lo >> 40) & 255;
    base = (hi << 32) | ((lo >> 32) & 0xff000000) | ((lo >> 16) & 0xffffff);
    if (hi >> 32 || !canonical(base) || (attr & 0x9f) != (field == 2 ? 0x82 : 0x89))
        STOP;
    if (field == 2) s->ldt = v;
    else {
        uint64_t busy = attr | 2;
        TRY(data(d, s->gdt + v + 5, 1, &busy, true));
        s->tr = v;
    }
    return OK;
}

static X86Step load_table(Decode *d, unsigned field, uint64_t a)
{
    X86System *s=d->cpu;
    uint64_t base,v;
    TRY(data(d, a, 2, &v, false));
    TRY(data(d, a + 2, s->code64 ? 8 : 4, &base, false));
    if (field == 2) { s->gdt = base; s->gdt_limit = v; }
    else { s->idt = base; s->idt_limit = v; }
    return OK;
}

static X86Step monitor_wait(Decode *d, unsigned m)
{
    X86System *s=d->cpu;
    uint64_t *g=s->frame.gpr;
    if (m == 0xc8 && s->code64) { // MONITOR
        if ((uint32_t)g[CX] || (uint32_t)g[DX]) STOP;
        uint64_t va = d->addr32 ? (uint32_t)g[AX] : g[AX];
        X86Walk w = x86_walk(d->mem, va, X86_READ, false);
        if (w.status != X86_MAPPED) return fault(w.status, va, w.error);
        uint64_t line = w.physical & ~UINT64_C(63);
        if (s->smp) {
            X86SMPVCPU *v = &s->smp->vcpu[s->apic_id];
            x86_smp_mark_monitored(s->smp, line >> 12);
            __atomic_store_n(&v->monitored_line, line, __ATOMIC_RELAXED);
            __atomic_store_n(&v->monitor_armed, 1u, __ATOMIC_RELEASE);
        } else {
            s->monitored_line = line;
            s->monitor_armed = true;
        }
        return OK;
    }
    if (m == 0xc9 && s->code64) { // MWAIT
        if ((uint32_t)g[CX] > 1) STOP;
        if (s->smp) {
            X86SMPVCPU *v = &s->smp->vcpu[s->apic_id];
            if (!__atomic_load_n(&v->monitor_armed, __ATOMIC_ACQUIRE)) return OK;
            X86Step r = idle(d, g[CX] & 1, true);
            __atomic_store_n(&v->monitor_armed, 0u, __ATOMIC_RELEASE);
            return r;
        }
        if (!s->monitor_armed) return OK;
        s->monitor_armed = false;
        return idle(d, g[CX] & 1, true);
    }
    STOP;
}

bool x86_block_monitor(X86System *s, X86Memory *mem, unsigned m, bool addr32)
{
    if (user_mode(s)) return false;
    Decode d={.mem=mem,.cpu=s,.addr32=addr32};
    bool armed=s->monitor_armed;
    if (!monitor_wait(&d,m).status) return true;
    s->monitor_armed=armed;
    return false;
}

bool x86_block_table(X86System *s, X86Memory *mem, uint64_t operand, unsigned operation, bool memory)
{
    if (user_mode(s)) return false;
    Decode d={.mem=mem,.cpu=s,.scalar=true};
    if (operation>=4) return !load_table(&d,operation-4,operand).status;
    if (memory && data(&d,operand,2,&operand,false).status) return false;
    return !load_selector(&d,operation,(uint16_t)operand).status;
}

bool x86_block_far_return(X86System *s, X86Memory *mem)
{
    if (user_mode(s) || s->code64) return false;
    X86System next=*s;
    Decode d={.mem=mem,.cpu=&next,.scalar=true};
    uint64_t pc,cs;
    if (pop(&d,&pc).status || pop(&d,&cs).status || segment(&d,1,cs).status) return false;
    next.frame.rip=pc;
    *s=next;
    return true;
}

static X86Step vector_memory(Decode *d, uint64_t va, void *bytes, unsigned n, bool store);
static X86Step table_store(Decode *d, uint64_t va, uint8_t bytes[10])
{
    return vector_memory(d, va, bytes, 10, true);
}

static X86Step control(Decode *d, unsigned op)
{
    X86System *s = d->cpu;
    uint64_t *g = s->frame.gpr, m, v;
    if (op == 0x30 || op == 0x32) return model_register(s,op);
    TRY(fetch(d, 1, &m));
    unsigned field = (m >> 3) & 7, r = (m & 7) + ((d->rex & 1) << 3);
    if (op == 0) {
        if (!s->code64 || field > 3) STOP;
        Operand o;
        TRY(modrm(d, m, &o));
        if (field < 2) { // SLDT, STR: XNU saves them before it sleeps
            v = field ? s->tr : s->ldt;
            return access_op(d, o, o.memory ? 2 : 8, &v, true);
        }
        TRY(access_op(d, o, 2, &v, false));
        return load_selector(d,field,v);
    }
    if (op==1 && (m==0xc8 || m==0xc9)) return monitor_wait(d,m);
    if (op == 1 && m == 0xf8 && s->code64) {
        v = s->gs_base;
        s->gs_base = s->kernel_gs_base;
        s->kernel_gs_base = v;
        return OK;
    }
    if (op == 1) {
        Operand o;
        TRY(modrm(d, m, &o));
        if (!o.memory) STOP;
        if (field == 7) { s->tlb_flushes++; return OK; } // INVLPG: flush DBT TLBs on next slice
        if (field < 2 && s->code64) { // SGDT, SIDT
            uint8_t bytes[10];
            memcpy(bytes, field ? &s->idt_limit : &s->gdt_limit, 2);
            memcpy(bytes+2, field ? &s->idt : &s->gdt, 8);
            return table_store(d, address(d, o), bytes);
        }
        if (field != 2 && field != 3) STOP;
        uint64_t a = address(d, o);
        return load_table(d,field,a);
    }
    if (m < 0xc0 || (d->rex & 4)) STOP;
    uint64_t *reg;
    switch (field) {
    case 0: reg = &s->cr0; break;
    case 2: // written when XNU restores its state after sleep
        if (op != 0x20) { s->cr2 = narrow(d, g[r]); return OK; }
        reg = &s->cr2;
        break;
    case 3: reg = &d->mem->cr3; break;
    case 4: reg = &s->cr4; break;
    default: STOP;
    }
    if (op == 0x20) {
        g[r] = narrow(d, *reg);
        return OK;
    }
    v = narrow(d, g[r]);
    if (field == 0) {
        if (!(v & 1) || (v & ~UINT64_C(0xe005003f))) STOP;
        if (v & PG) {
            if (!(s->cr4 & PAE) || !(s->efer & LME) || !(v & WP)) STOP;
            s->efer |= LMA;
        } else if (s->code64) STOP;
        else s->efer &= ~(uint64_t)LMA;
        s->tlb_flushes++;
    } else if (field == 3) {
        if ((v & 4095) || v >= d->mem->size) STOP;
        s->cr3_writes++;
        s->tlb_flushes++;
    } else if ((v & ~UINT64_C(0x7ff)) || ((s->cr0 & PG) && !(v & PAE))) STOP;
    else s->tlb_flushes++;
    *reg = v;
    return OK;
}

static X86Step smp_resolve_ram_write(Decode *d, uint64_t va, unsigned size, X86Operand *out)
{
    X86Memory *mem = d->mem;
    *out = (X86Operand){ .first_bytes = size, .physical = {va} };
    if (d->cpu->cr0 & PG) {
        if ((va & 4095) <= 4096 - size) {
            X86Walk w = translated(mem, va, X86_WRITE, user_mode(d->cpu));
            if (w.status != X86_MAPPED) return fault(w.status, va, w.error);
            out->physical[0] = w.physical;
        } else {
            *out = x86_operand(mem, va, size, X86_WRITE, user_mode(d->cpu));
            note_operand(out,size);
            if (out->status != X86_MAPPED) return fault(out->status, out->fault_address, out->error);
        }
    } else if (va >= mem->size || size > mem->size - va) {
        return fault(X86_FALLBACK, va, 0);
    }
    return OK;
}

static uint64_t smp_cas_size(uint8_t *p, unsigned size, uint64_t *exp, uint64_t desired)
{
    if (size == 1) {
        uint8_t e = (uint8_t)*exp;
        bool ok = __atomic_compare_exchange_n(p, &e, (uint8_t)desired, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
        *exp = e;
        return ok;
    }
    if (size == 2) {
        uint16_t e = (uint16_t)*exp;
        bool ok = __atomic_compare_exchange_n((uint16_t *)p, &e, (uint16_t)desired, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
        *exp = e;
        return ok;
    }
    if (size == 4) {
        uint32_t e = (uint32_t)*exp;
        bool ok = __atomic_compare_exchange_n((uint32_t *)p, &e, (uint32_t)desired, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
        *exp = e;
        return ok;
    }
    uint64_t e = *exp;
    bool ok = __atomic_compare_exchange_n((uint64_t *)p, &e, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
    *exp = e;
    return ok;
}

static uint64_t smp_load_size(const uint8_t *p, unsigned size)
{
    if (size == 1) return __atomic_load_n(p, __ATOMIC_ACQUIRE);
    if (size == 2) return __atomic_load_n((const uint16_t *)p, __ATOMIC_ACQUIRE);
    if (size == 4) return __atomic_load_n((const uint32_t *)p, __ATOMIC_ACQUIRE);
    return __atomic_load_n((const uint64_t *)p, __ATOMIC_ACQUIRE);
}

static X86Step alu(Decode *d, unsigned kind, Operand dst, uint64_t b, unsigned size, bool test)
{
    X86System *s = d->cpu;
    uint64_t a, value, mask = width_mask(size), flags = s->frame.rflags;
    bool cin = (kind == 2 || kind == 3) && (flags & CF);
    if (kind == 2) kind = 0;
    if (kind == 3) kind = 5;
    if (d->lock && s->smp && dst.memory && !test && kind != 7) {
        uint64_t va = address(d, dst) + (d->gs ? s->gs_base : 0);
        X86Operand m;
        TRY(smp_resolve_ram_write(d, va, size, &m));
        if (m.first_bytes == size && !(m.physical[0] & (size - 1))) {
            uint8_t *ram = d->mem->ram + m.physical[0];
            a = smp_load_size(ram, size);
            for (;;) {
                switch (kind) {
                case 0: value = a + b + cin; break;
                case 1: value = a | b; break;
                case 4: value = a & b; break;
                case 5: value = a - b - cin; break;
                default: value = a ^ b; break;
                }
                value &= mask;
                if (smp_cas_size(ram, size, &a, value)) break;
            }
            snoop(s, m.physical[0], size);
            x86_smp_notify_write_pfn(s->smp, s->apic_id, m.physical[0] >> 12);
        } else {
            os_unfair_lock_lock(&s->smp->platform_lock);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            { X86Step rd_ = access_op(d, dst, size, &a, false); if (rd_.status) { os_unfair_lock_unlock(&s->smp->platform_lock); return rd_; } }
            switch (kind) {
            case 0: value = a + b + cin; break;
            case 1: value = a | b; break;
            case 4: value = a & b; break;
            case 5: value = a - b - cin; break;
            default: value = a ^ b; break;
            }
            value &= mask;
            X86Step wr = access_op(d, dst, size, &value, true);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            os_unfair_lock_unlock(&s->smp->platform_lock);
            if (wr.status) return wr;
        }
        if (kind == 1 || kind == 4 || kind == 6)
            flags = arithmetic_flags(flags, value, 0, value, size, false);
        else
            flags = arithmetic_flags(flags, a, b, value, size, kind != 0);
        if (cin && (kind == 0 ? value == a : a == (b & mask)))
            flags |= CF;
        s->frame.rflags = flags;
        return OK;
    }
    TRY(access_op(d, dst, size, &a, false));
    switch (kind) {
    case 0: value = a + b + cin; break;
    case 1: value = a | b; break;
    case 4: value = a & b; break;
    case 5: case 7: value = a - b - cin; break;
    default: value = a ^ b; break;
    }
    value &= mask;
    if (kind == 1 || kind == 4 || kind == 6)
        flags = arithmetic_flags(flags, value, 0, value, size, false);
    else
        flags = arithmetic_flags(flags, a, b, value, size, kind != 0);
    if (cin && (kind == 0 ? value == a : a == (b & mask)))
        flags |= CF;
    if (!test && kind != 7)
        TRY(access_op(d, dst, size, &value, true));
    s->frame.rflags = flags;
    return OK;
}

// CPUID describes the target Core 2 model (1 or 2 logical cores).
// Unsupported instructions still stop before modifying architectural state.
static void cpuid(const X86System *s, uint64_t *g)
{
    unsigned ncpu = s->smp ? s->smp->ncpu : 1;
    uint32_t leaf = g[AX], index = g[CX];
    g[AX] = g[BX] = g[CX] = g[DX] = 0;
    switch (leaf) {
    case 0:
        g[AX] = 5;
        g[BX] = 0x756e6547; g[DX] = 0x49656e69; g[CX] = 0x6c65746e;
        break;
    case 1:
        g[AX] = 0x10676;
        g[BX] = ((uint32_t)s->apic_id << 24) | (ncpu << 16) | 0x0800u;
        g[CX] = 0x80082209; // Virtual CPU. Use guest virtual power management.
        g[DX] = 0x078aab7f | (ncpu > 1 ? (1u << 28) : 0u); // HTT bit when ncpu > 1
        break;
    case 2: g[AX] = 1; break;
    case 4:
        if (index < 3) {
            g[AX] = (index == 2 ? 0x43 : 0x21 + index);
            if (ncpu > 1) {
                g[AX] |= (ncpu - 1u) << 26; // max cores per package - 1
                if (index == 2) g[AX] |= (ncpu - 1u) << 14; // shared L2 across cores
            }
            g[BX] = (7 << 22) | 63;
            g[CX] = index == 2 ? 8191 : 63;
        }
        break;
    case 5:
        g[AX] = g[BX] = 64;
        g[CX] = 3; // Extensions and masked-interrupt wake
        g[DX] = 0x10; // One C1 substate
        break;
    case 0x40000000:
        g[AX] = 0x40000000;
        g[BX] = 0x6c6f7450; g[CX] = 0x20796d65; g[DX] = 0x20204d56; // Ptolemy VM
        break;
    case 0x80000000: g[AX] = 0x80000008; break;
    case 0x80000001: g[DX] = 0x20100800; break;
    case 0x80000002: case 0x80000003: case 0x80000004: {
        static const char brand[48] = "Ptolemy Virtual CPU";
        uint32_t part[4];
        memcpy(part, brand + (leaf - 0x80000002) * 16, 16);
        g[AX] = part[0]; g[BX] = part[1]; g[CX] = part[2]; g[DX] = part[3];
        break;
    }
    case 0x80000006: g[CX] = 0x10006040; break;
    case 0x80000008: g[AX] = 0x3024; break;
    }
}

enum Entry { EXCEPTION, SOFTWARE, EXTERNAL };
static X86Step interrupt(Decode *, unsigned, const X86Step *, enum Entry);

static X86Step lazy_fpu(Decode *d)
{
    d->pc = d->cpu->frame.rip;
    return interrupt(d,7,NULL,EXCEPTION);
}

// MC146818 calendar on the desktop board. The epoch is sampled once
// at power-on. The guest can change its own clock without host writes.
static unsigned encode_rtc(unsigned x, bool binary)
{
    return binary ? x : (x/10)*16 + x%10;
}

static unsigned decode_rtc(unsigned x, bool binary)
{
    return binary ? x : (x>>4)*10 + (x&15);
}

static bool rtc_port(X86RTC *r, unsigned port, uint64_t ticks, bool out, uint64_t *value)
{
    unsigned bank = (port >> 1) & 1;
    if (!(port & 1)) {
        if (out) r->index[bank] = *value;
        else *value = r->index[bank];
        return true;
    }
    unsigned i = (r->index[bank] & 127) + 128*bank;
    uint8_t *c = r->cmos;
    bool binary = c[11]&4;
    if (!(c[11]&128) && (i <= 11 || i == 0x32)) {
        time_t seconds = r->epoch + (int64_t)(ticks/2000000000);
        struct tm t;
        if (!gmtime_r(&seconds,&t)) return false;
        c[0]=encode_rtc(t.tm_sec,binary);
        c[2]=encode_rtc(t.tm_min,binary);
        c[4]=encode_rtc(t.tm_hour,binary);
        c[6]=encode_rtc(t.tm_wday+1,binary);
        c[7]=encode_rtc(t.tm_mday,binary);
        c[8]=encode_rtc(t.tm_mon+1,binary);
        c[9]=encode_rtc((t.tm_year+1900)%100,binary);
        c[0x32]=encode_rtc((t.tm_year+1900)/100,binary);
    }
    if (out) {
        if (i==11 && (c[11]&128) && !(*value&128)) {
            struct tm t = {0};
            t.tm_sec=decode_rtc(c[0],binary);
            t.tm_min=decode_rtc(c[2],binary);
            t.tm_hour=decode_rtc(c[4],binary);
            t.tm_mday=decode_rtc(c[7],binary);
            t.tm_mon=(int)decode_rtc(c[8],binary)-1;
            t.tm_year=(int)(decode_rtc(c[0x32],binary)*100+decode_rtc(c[9],binary))-1900;
            r->epoch=timegm(&t)-(int64_t)(ticks/2000000000);
        }
        if (i!=12 && i!=13) c[i]=i==10 ? *value&127 : *value;
    } else *value = c[i];
    return true;
}

// Validate both pages before any vector store. Never route vector accesses to MMIO.
static X86Step vector_memory(Decode *d, uint64_t va, void *buffer, unsigned bytes, bool store)
{
    X86System *s = d->cpu;
    if (!(s->cr0 & PG)) STOP;
    X86Access access=store ? X86_WRITE : X86_READ;
    if ((va&4095)<=4096-bytes) {
        X86Walk w=translated(d->mem,va,access,user_mode(s));
#ifdef PT_XNU_PRIMARY
        if (!d->scalar && w.status==X86_FALLBACK && s->bus && s->bus->video) {
            X86Walk video=x86_video_walk(d->mem,va,access,user_mode(s));
            if (video.status==X86_MAPPED) {
                if (s->smp) os_unfair_lock_lock(&s->smp->platform_lock);
                bool ok=s->bus->video(s->bus,video.physical,buffer,bytes,store);
                if (s->smp) os_unfair_lock_unlock(&s->smp->platform_lock);
                if (ok) return OK;
            }
        }
#endif
        if (w.status!=X86_MAPPED) return fault(w.status,va,w.error);
        if (store) {
            snoop(s,w.physical,bytes);
            memcpy(d->mem->ram+w.physical,buffer,bytes);
        } else memcpy(buffer,d->mem->ram+w.physical,bytes);
        return OK;
    }
    X86Operand o = x86_operand(d->mem, va, bytes, access, user_mode(s));
    if (o.status != X86_MAPPED) return fault(o.status, o.fault_address, o.error);
    if (store) note_operand(&o,bytes);
    for (unsigned i=0, at=0; at<bytes; ++i) {
        unsigned n = i ? bytes-at : o.first_bytes;
        uint8_t *p = d->mem->ram + o.physical[i], *part = (uint8_t *)buffer+at;
        if (store) {
            snoop(s, o.physical[i], n);
            memcpy(p, part, n);
        } else memcpy(part, p, n);
        at += n;
    }
    return OK;
}

// Honor guest rounding in software-visible operations. Restore the thread's
// FP environment before returning to the instruction dispatcher.
static double sse_math(unsigned op, bool single, double a, double b, uint32_t *csr)
{
#pragma STDC FENV_ACCESS ON
    static const int rounding[]={FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO};
    fenv_t saved;
    feholdexcept(&saved);
    fesetround(rounding[(*csr>>13)&3]);
    double threshold=single ? 0x1p-126 : 0x1p-1022;
    if (*csr&64) {
        // Quiet compares: a NaN operand, or the unused first operand of
        // a conversion, must not raise Invalid here.
        if (__builtin_isless(fabs(a),threshold)) a=copysign(0,a);
        if (__builtin_isless(fabs(b),threshold)) b=copysign(0,b);
    }
    if (single) {
        float x=a, y=b;
        switch (op) {
        case 0x151: a=sqrtf(y); break;
        case 0x158: a=x+y; break;
        case 0x159: a=x*y; break;
        case 0x15a: a=y; break;
        case 0x15c: a=x-y; break;
        case 0x15d: a=x<y ? x : y; break;
        case 0x15e: a=x/y; break;
        case 0x15f: a=x>y ? x : y; break;
        }
    } else {
        switch (op) {
        case 0x151: a=sqrt(b); break;
        case 0x158: a+=b; break;
        case 0x159: a*=b; break;
        case 0x15a: a=(float)b; break;
        case 0x15c: a-=b; break;
        case 0x15d: a=a<b ? a : b; break;
        case 0x15e: a/=b; break;
        case 0x15f: a=a>b ? a : b; break;
        }
    }
    if (op==0x15a) threshold=single ? 0x1p-1022 : 0x1p-126;
    // MIN and MAX select an operand: there is no result to flush.
    if ((*csr&0x8000) && op!=0x15d && op!=0x15f && a!=0 && __builtin_isless(fabs(a),threshold)) {
        a=copysign(0,a);
        *csr |= 0x30;
    }
    int raised=fetestexcept(FE_ALL_EXCEPT);
    fesetenv(&saved);
    if (raised&FE_INVALID) *csr|=1;
    if (raised&FE_DIVBYZERO) *csr|=4;
    if (raised&FE_OVERFLOW) *csr|=8;
    if (raised&FE_UNDERFLOW) *csr|=16;
    if (raised&FE_INEXACT) *csr|=32;
    return a;
}

// MXCSR.DAZ covers the compares as well: a subnormal operand reads as zero.
static double sse_input(double v, bool single, uint32_t csr)
{
    return (csr&64) && fabs(v)<(single ? 0x1p-126 : 0x1p-1022) ? copysign(0,v) : v;
}

static double sse_integer(int64_t v, bool single, uint32_t *csr)
{
#pragma STDC FENV_ACCESS ON
    static const int rounding[]={FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO};
    fenv_t saved;
    feholdexcept(&saved);
    fesetround(rounding[(*csr>>13)&3]);
    double result=single ? (double)(float)v : (double)v;
    if (fetestexcept(FE_INEXACT)) *csr|=32;
    fesetenv(&saved);
    return result;
}

static double sse_round(double v, unsigned mode)
{
    switch (mode&3) {
    case 0: return nearbyint(v);
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return trunc(v);
    }
}

// SSE4.1 ROUNDPS/PD/SS/SD. Decode the immediate before RIP-relative
// addressing and commit lanes together, preserving the scalar upper lanes.
static X86Step vector_round(Decode *d, unsigned op)
{
    X86System *s=d->cpu;
    if (!(s->cr4&512) || (s->cr0&4)) STOP;
    if (s->cr0&8) return lazy_fpu(d);
    uint64_t m,imm;
    TRY(fetch(d,1,&m));
    Operand rm;
    TRY(modrm(d,m,&rm));
    TRY(fetch(d,1,&imm));
    unsigned width=(op&1) ? 8 : 4, length=(op&2) ? width : 16;
    unsigned reg=((m>>3)&7)|((d->rex&4)<<1);
    uint8_t result[16];
    if (rm.memory) {
        uint64_t va=address(d,rm)+(d->gs ? s->gs_base : 0);
        if (length==16 && (va&15)) STOP;
        TRY(vector_memory(d,va,result,length,false));
    } else memcpy(result,s->xmm[rm.reg],length);
    unsigned mode=(imm&4) ? s->mxcsr>>13 : imm;
    unsigned exceptions=0;
    for (unsigned i=0;i<length;i+=width) {
        uint64_t bits=0;
        memcpy(&bits,result+i,width);
        uint64_t sign=1ull<<(8*width-1);
        uint64_t exponent=width==8 ? 0x7ff0000000000000ull : 0x7f800000;
        uint64_t quiet=width==8 ? 1ull<<51 : 1u<<22;
        if ((bits&exponent)==exponent) {
            if ((bits&~(sign|exponent)) && !(bits&quiet)) {
                exceptions|=1;
                bits|=quiet;
            }
            memcpy(result+i,&bits,width);
            continue;
        }
        if (!(bits&exponent) && (s->mxcsr&64)) bits&=sign;
        double value;
        if (width==8) memcpy(&value,&bits,8);
        else {
            float f;
            memcpy(&f,&bits,4);
            value=f;
        }
        double rounded=sse_round(value,mode);
        if (rounded!=value && !(imm&8)) exceptions|=32;
        if (width==8) memcpy(result+i,&rounded,8);
        else {
            float f=(float)rounded;
            memcpy(result+i,&f,4);
        }
    }
    if (exceptions & ~(s->mxcsr>>7)) STOP;
    s->mxcsr|=exceptions;
    memcpy(s->xmm[reg],result,length);
    return OK;
}

typedef union {
    uint8_t b[16]; int8_t sb[16]; uint16_t w[8]; int16_t sw[8];
    uint32_t d[4]; int32_t sd[4]; uint64_t q[2]; int64_t sq[2];
    float f[4]; double pd[2];
} Lanes;

static int16_t saturate16(int32_t v) { return v>32767 ? 32767 : v<-32768 ? -32768 : (int16_t)v; }

// SSSE3 and SSE4.1 on XMM registers (66 prefix): the 0F 38 opcodes, and
// with `wide` the 0F 3A opcodes, which carry an immediate. CPUID offers
// both sets, and code generators that ask, like the one inside Apple's
// software OpenGL renderer, then use all of them.
static X86Step vector_sse4(Decode *d, bool wide, unsigned op)
{
    X86System *s=d->cpu;
    if (!(s->cr4&512) || (s->cr0&4)) STOP;
    if (s->cr0&8) return lazy_fpu(d);
    uint64_t m,imm=0;
    TRY(fetch(d,1,&m));
    Operand rm;
    TRY(modrm(d,m,&rm));
    if (wide) TRY(fetch(d,1,&imm));
    unsigned reg=((m>>3)&7)|((d->rex&4)<<1);
    uint64_t va=rm.memory ? address(d,rm)+(d->gs ? s->gs_base : 0) : 0;
    bool rexw=(d->rex&8)!=0;
    Lanes a,b,r;
    memcpy(&a,s->xmm[reg],16);

    if (wide && op>=0x14 && op<=0x17) {
        // PEXTRB, PEXTRW, PEXTRD/Q, EXTRACTPS: from the register field out.
        uint64_t value;
        unsigned bytes;
        switch (op) {
        case 0x14: value=a.b[imm&15]; bytes=1; break;
        case 0x15: value=a.w[imm&7]; bytes=2; break;
        case 0x16: if (rexw) { value=a.q[imm&1]; bytes=8; break; } // fall through
        default: value=a.d[imm&3]; bytes=4; break;
        }
        if (op==0x17 && rexw) bytes=4;
        if (rm.memory) return vector_memory(d,va,&value,bytes,true);
        s->frame.gpr[rm.reg]=value; // zero-extended
        return OK;
    }
    if (wide && (op==0x20 || op==0x22)) {
        // PINSRB, PINSRD/Q: from a general register or memory.
        unsigned bytes=op==0x20 ? 1 : rexw ? 8 : 4;
        uint64_t value=0;
        if (rm.memory) TRY(vector_memory(d,va,&value,bytes,false));
        else value=s->frame.gpr[rm.reg];
        if (op==0x20) a.b[imm&15]=(uint8_t)value;
        else if (rexw) a.q[imm&1]=value;
        else a.d[imm&3]=(uint32_t)value;
        memcpy(s->xmm[reg],&a,16);
        return OK;
    }
    if (wide && op==0x21) { // INSERTPS
        uint32_t value;
        if (rm.memory) TRY(vector_memory(d,va,&value,4,false));
        else memcpy(&value,s->xmm[rm.reg]+4*((imm>>6)&3),4);
        a.d[(imm>>4)&3]=value;
        for (unsigned i=0;i<4;i++) if (imm&(1u<<i)) a.d[i]=0;
        memcpy(s->xmm[reg],&a,16);
        return OK;
    }
    if (!wide && ((op>=0x20 && op<=0x25) || (op>=0x30 && op<=0x35))) {
        // PMOVSX and PMOVZX read only as much as they widen.
        static const uint8_t from[]={1,1,1,2,2,4}, to[]={2,4,8,4,8,8};
        unsigned narrow=from[op&7], wider=to[op&7], count=16/wider;
        uint8_t in[8]={0};
        if (rm.memory) TRY(vector_memory(d,va,in,count*narrow,false));
        else memcpy(in,s->xmm[rm.reg],8);
        memset(&r,0,16);
        for (unsigned i=0;i<count;i++) {
            uint64_t value=0;
            memcpy(&value,in+i*narrow,narrow);
            if (op<0x30 && (value>>(8*narrow-1))) value|=~UINT64_C(0)<<(8*narrow-1);
            memcpy(r.b+i*wider,&value,wider);
        }
        memcpy(s->xmm[reg],&r,16);
        return OK;
    }
    if (!wide && op==0x2a) { // MOVNTDQA
        if (!rm.memory || (va&15)) STOP;
        TRY(vector_memory(d,va,&r,16,false));
        memcpy(s->xmm[reg],&r,16);
        return OK;
    }
    if (rm.memory) {
        if (va&15) STOP;
        TRY(vector_memory(d,va,&b,16,false));
    } else memcpy(&b,s->xmm[rm.reg],16);
    r=a;
    if (wide) {
        switch (op) {
        case 0x0c: for (int i=0;i<4;i++) if (imm&(1u<<i)) r.d[i]=b.d[i]; break;      // BLENDPS
        case 0x0d: for (int i=0;i<2;i++) if (imm&(1u<<i)) r.q[i]=b.q[i]; break;      // BLENDPD
        case 0x0e: for (int i=0;i<8;i++) if (imm&(1u<<i)) r.w[i]=b.w[i]; break;      // PBLENDW
        case 0x40: { // DPPS
            float sum=0;
            for (int i=0;i<4;i++) if (imm&(16u<<i)) sum+=a.f[i]*b.f[i];
            for (int i=0;i<4;i++) r.f[i]=(imm&(1u<<i)) ? sum : 0;
            break;
        }
        case 0x41: { // DPPD
            double sum=0;
            for (int i=0;i<2;i++) if (imm&(16u<<i)) sum+=a.pd[i]*b.pd[i];
            for (int i=0;i<2;i++) r.pd[i]=(imm&(1u<<i)) ? sum : 0;
            break;
        }
        case 0x42: { // MPSADBW
            unsigned from=(imm&4) ? 4 : 0, block=4*(imm&3);
            for (int i=0;i<8;i++) {
                unsigned sum=0;
                for (int k=0;k<4;k++) {
                    int difference=a.b[from+i+k]-b.b[block+k];
                    sum+=(unsigned)(difference<0 ? -difference : difference);
                }
                r.w[i]=(uint16_t)sum;
            }
            break;
        }
        default: STOP;
        }
        memcpy(s->xmm[reg],&r,16);
        return OK;
    }
    Lanes mask;
    memcpy(&mask,s->xmm[0],16);
    switch (op) {
    case 0x00: for (int i=0;i<16;i++) r.b[i]=(b.b[i]&0x80) ? 0 : a.b[b.b[i]&15]; break;                  // PSHUFB
    case 0x01: for (int i=0;i<4;i++) { r.w[i]=(uint16_t)(a.w[2*i]+a.w[2*i+1]); r.w[4+i]=(uint16_t)(b.w[2*i]+b.w[2*i+1]); } break;
    case 0x02: for (int i=0;i<2;i++) { r.d[i]=a.d[2*i]+a.d[2*i+1]; r.d[2+i]=b.d[2*i]+b.d[2*i+1]; } break;
    case 0x03: for (int i=0;i<4;i++) { r.sw[i]=saturate16(a.sw[2*i]+a.sw[2*i+1]); r.sw[4+i]=saturate16(b.sw[2*i]+b.sw[2*i+1]); } break;
    case 0x04: for (int i=0;i<8;i++) r.sw[i]=saturate16(a.b[2*i]*b.sb[2*i]+a.b[2*i+1]*b.sb[2*i+1]); break; // PMADDUBSW
    case 0x05: for (int i=0;i<4;i++) { r.w[i]=(uint16_t)(a.w[2*i]-a.w[2*i+1]); r.w[4+i]=(uint16_t)(b.w[2*i]-b.w[2*i+1]); } break;
    case 0x06: for (int i=0;i<2;i++) { r.d[i]=a.d[2*i]-a.d[2*i+1]; r.d[2+i]=b.d[2*i]-b.d[2*i+1]; } break;
    case 0x07: for (int i=0;i<4;i++) { r.sw[i]=saturate16(a.sw[2*i]-a.sw[2*i+1]); r.sw[4+i]=saturate16(b.sw[2*i]-b.sw[2*i+1]); } break;
    case 0x08: for (int i=0;i<16;i++) r.b[i]=b.sb[i]<0 ? (uint8_t)-a.b[i] : b.sb[i] ? a.b[i] : 0; break;   // PSIGN
    case 0x09: for (int i=0;i<8;i++) r.w[i]=b.sw[i]<0 ? (uint16_t)-a.w[i] : b.sw[i] ? a.w[i] : 0; break;
    case 0x0a: for (int i=0;i<4;i++) r.d[i]=b.sd[i]<0 ? 0u-a.d[i] : b.sd[i] ? a.d[i] : 0; break;
    case 0x0b: for (int i=0;i<8;i++) r.w[i]=(uint16_t)((((a.sw[i]*b.sw[i])>>14)+1)>>1); break;             // PMULHRSW
    case 0x10: for (int i=0;i<16;i++) if (mask.b[i]&0x80) r.b[i]=b.b[i]; break;                            // PBLENDVB
    case 0x14: for (int i=0;i<4;i++) if (mask.d[i]>>31) r.d[i]=b.d[i]; break;                              // BLENDVPS
    case 0x15: for (int i=0;i<2;i++) if (mask.q[i]>>63) r.q[i]=b.q[i]; break;                              // BLENDVPD
    case 0x17: { // PTEST
        bool zero=!((a.q[0]&b.q[0])|(a.q[1]&b.q[1])), carry=!((~a.q[0]&b.q[0])|(~a.q[1]&b.q[1]));
        s->frame.rflags=(s->frame.rflags&~UINT64_C(0x8d5))|(zero ? 0x40 : 0)|(carry ? 1 : 0);
        return OK;
    }
    case 0x1c: for (int i=0;i<16;i++) r.b[i]=b.sb[i]<0 ? (uint8_t)-b.b[i] : b.b[i]; break;                 // PABS
    case 0x1d: for (int i=0;i<8;i++) r.w[i]=b.sw[i]<0 ? (uint16_t)-b.w[i] : b.w[i]; break;
    case 0x1e: for (int i=0;i<4;i++) r.d[i]=b.sd[i]<0 ? 0u-b.d[i] : b.d[i]; break;
    case 0x28: for (int i=0;i<2;i++) r.sq[i]=(int64_t)a.sd[2*i]*b.sd[2*i]; break;                          // PMULDQ
    case 0x29: for (int i=0;i<2;i++) r.q[i]=a.q[i]==b.q[i] ? ~UINT64_C(0) : 0; break;                      // PCMPEQQ
    case 0x2b: // PACKUSDW
        for (int i=0;i<4;i++) {
            r.w[i]=a.sd[i]<0 ? 0 : a.sd[i]>65535 ? 65535 : (uint16_t)a.sd[i];
            r.w[4+i]=b.sd[i]<0 ? 0 : b.sd[i]>65535 ? 65535 : (uint16_t)b.sd[i];
        }
        break;
    case 0x38: for (int i=0;i<16;i++) r.sb[i]=a.sb[i]<b.sb[i] ? a.sb[i] : b.sb[i]; break;                  // PMINSB
    case 0x39: for (int i=0;i<4;i++) r.sd[i]=a.sd[i]<b.sd[i] ? a.sd[i] : b.sd[i]; break;
    case 0x3a: for (int i=0;i<8;i++) r.w[i]=a.w[i]<b.w[i] ? a.w[i] : b.w[i]; break;
    case 0x3b: for (int i=0;i<4;i++) r.d[i]=a.d[i]<b.d[i] ? a.d[i] : b.d[i]; break;
    case 0x3c: for (int i=0;i<16;i++) r.sb[i]=a.sb[i]>b.sb[i] ? a.sb[i] : b.sb[i]; break;                  // PMAXSB
    case 0x3d: for (int i=0;i<4;i++) r.sd[i]=a.sd[i]>b.sd[i] ? a.sd[i] : b.sd[i]; break;
    case 0x3e: for (int i=0;i<8;i++) r.w[i]=a.w[i]>b.w[i] ? a.w[i] : b.w[i]; break;
    case 0x3f: for (int i=0;i<4;i++) r.d[i]=a.d[i]>b.d[i] ? a.d[i] : b.d[i]; break;
    case 0x40: for (int i=0;i<4;i++) r.d[i]=a.d[i]*b.d[i]; break;                                          // PMULLD
    case 0x41: { // PHMINPOSUW
        unsigned least=0;
        for (unsigned i=1;i<8;i++) if (b.w[i]<b.w[least]) least=i;
        memset(&r,0,16);
        r.w[0]=b.w[least];
        r.w[1]=(uint16_t)least;
        break;
    }
    default: STOP;
    }
    memcpy(s->xmm[reg],&r,16);
    return OK;
}

static bool mmx_opcode(unsigned op)
{
    return (op>=0x160 && op<=0x16b) || (op>=0x16e && op<=0x177) || op==0x17e || op==0x17f ||
           op==0x1c4 || op==0x1c5 || (op>=0x1d1 && op<=0x1d5) || (op>=0x1d7 && op<=0x1e5) ||
           (op>=0x1e7 && op<=0x1ef) || (op>=0x1f1 && op<=0x1fe) ||
           op==0x12a || op==0x12c || op==0x12d;
}

static uint64_t mmx_shift(unsigned op, uint64_t value, uint64_t count)
{
    Lanes v={.q={value,0}};
    unsigned kind=op&3, right=(op&0xf0)==0xd0, arithmetic=(op&0xf0)==0xe0; // 1 words, 2 doublewords, 3 quadword
    unsigned bits=kind==1 ? 16 : kind==2 ? 32 : 64;
    if (arithmetic) {
        if (count>=bits) count=bits-1;
        if (kind==1) for (int i=0;i<4;i++) v.sw[i]=(int16_t)(v.sw[i]>>count);
        else for (int i=0;i<2;i++) v.sd[i]>>=count;
        return v.q[0];
    }
    if (count>=bits) return 0;
    if (kind==1) for (int i=0;i<4;i++) v.w[i]=(uint16_t)(right ? v.w[i]>>count : v.w[i]<<count);
    else if (kind==2) for (int i=0;i<2;i++) v.d[i]=right ? v.d[i]>>count : v.d[i]<<count;
    else v.q[0]=right ? v.q[0]>>count : v.q[0]<<count;
    return v.q[0];
}

// SSSE3 on MMX registers: 0F 38, and PALIGNR in 0F 3A, without a prefix.
static bool ssse3_opcode(unsigned op) { return op <= 0x0b || (op >= 0x1c && op <= 0x1e); }

static void mmx_in_use(X86System *s, unsigned reg, uint64_t value)
{
    memcpy(s->st[reg], &value, 8);
    memset(s->st[reg] + 8, 0xff, 2);
    s->ftw = 0xff;
    s->fsw &= ~0x3800;
}

static X86Step mmx_ssse3(Decode *d, bool align, unsigned op)
{
    X86System *s = d->cpu;
    if (s->cr0 & 4) STOP;
    if (s->cr0 & 8) return lazy_fpu(d);
    x86_x87_sync(s);
    uint64_t m, imm = 0;
    TRY(fetch(d, 1, &m));
    Operand rm;
    TRY(modrm(d, m, &rm));
    if (align) TRY(fetch(d, 1, &imm));
    unsigned reg = (m >> 3) & 7;
    Lanes a = {.q = {0, 0}}, b = {.q = {0, 0}}, r = {.q = {0, 0}};
    memcpy(&a, s->st[reg], 8);
    if (rm.memory) TRY(vector_memory(d, address(d, rm) + (d->gs ? s->gs_base : 0), &b, 8, false));
    else memcpy(&b, s->st[rm.reg & 7], 8);
    if (align) {
        __uint128_t both = (__uint128_t)a.q[0] << 64 | b.q[0];
        r.q[0] = imm >= 16 ? 0 : (uint64_t)(both >> (8 * imm));
        mmx_in_use(s, reg, r.q[0]);
        return OK;
    }
    switch (op) {
    case 0x00: for (int i = 0; i < 8; i++) r.b[i] = b.b[i] & 0x80 ? 0 : a.b[b.b[i] & 7]; break;
    case 0x01: for (int i = 0; i < 2; i++) { r.w[i] = (uint16_t)(a.w[2*i] + a.w[2*i+1]); r.w[2+i] = (uint16_t)(b.w[2*i] + b.w[2*i+1]); } break;
    case 0x02: r.d[0] = a.d[0] + a.d[1]; r.d[1] = b.d[0] + b.d[1]; break;
    case 0x03: for (int i = 0; i < 2; i++) { r.sw[i] = saturate16(a.sw[2*i] + a.sw[2*i+1]); r.sw[2+i] = saturate16(b.sw[2*i] + b.sw[2*i+1]); } break;
    case 0x04: for (int i = 0; i < 4; i++) r.sw[i] = saturate16(a.b[2*i] * b.sb[2*i] + a.b[2*i+1] * b.sb[2*i+1]); break;
    case 0x05: for (int i = 0; i < 2; i++) { r.w[i] = (uint16_t)(a.w[2*i] - a.w[2*i+1]); r.w[2+i] = (uint16_t)(b.w[2*i] - b.w[2*i+1]); } break;
    case 0x06: r.d[0] = a.d[0] - a.d[1]; r.d[1] = b.d[0] - b.d[1]; break;
    case 0x07: for (int i = 0; i < 2; i++) { r.sw[i] = saturate16(a.sw[2*i] - a.sw[2*i+1]); r.sw[2+i] = saturate16(b.sw[2*i] - b.sw[2*i+1]); } break;
    case 0x08: for (int i = 0; i < 8; i++) r.b[i] = (uint8_t)(b.sb[i] < 0 ? -a.sb[i] : b.sb[i] ? a.sb[i] : 0); break;
    case 0x09: for (int i = 0; i < 4; i++) r.w[i] = (uint16_t)(b.sw[i] < 0 ? -a.sw[i] : b.sw[i] ? a.sw[i] : 0); break;
    case 0x0a: for (int i = 0; i < 2; i++) r.d[i] = b.sd[i] < 0 ? 0u - a.d[i] : b.sd[i] ? a.d[i] : 0; break;
    case 0x0b: for (int i = 0; i < 4; i++) r.w[i] = (uint16_t)((((a.sw[i] * b.sw[i]) >> 14) + 1) >> 1); break;
    case 0x1c: for (int i = 0; i < 8; i++) r.b[i] = (uint8_t)(b.sb[i] < 0 ? -b.sb[i] : b.sb[i]); break;
    case 0x1d: for (int i = 0; i < 4; i++) r.w[i] = (uint16_t)(b.sw[i] < 0 ? -b.sw[i] : b.sw[i]); break;
    case 0x1e: for (int i = 0; i < 2; i++) r.d[i] = b.sd[i] < 0 ? 0u - b.d[i] : b.d[i]; break;
    default: STOP;
    }
    mmx_in_use(s, reg, r.q[0]);
    return OK;
}

// Between MMX and XMM registers: MOVDQ2Q, MOVQ2DQ, CVTPI2PD, CVTPD2PI,
// CVTTPD2PI, and the byte-masked stores of both sets.
static X86Step mmx_exchange(Decode *d, unsigned op, bool small, bool to_mmx)
{
    X86System *s = d->cpu;
    if ((s->cr0 & 4) || !(s->cr4 & 512)) STOP;
    if (s->cr0 & 8) return lazy_fpu(d);
    x86_x87_sync(s);
    uint64_t m;
    TRY(fetch(d, 1, &m));
    Operand rm;
    TRY(modrm(d, m, &rm));
    unsigned reg = (m >> 3) & 7, xreg = reg | ((d->rex & 4) << 1);
    uint64_t va = rm.memory ? address(d, rm) + (d->gs ? s->gs_base : 0) : 0, value;
    if (op == 0x1f7) { // MASKMOVQ, MASKMOVDQU: a byte only where the mask's top bit is set
        if (rm.memory || d->addr32) STOP;
        Lanes from = {.q = {0, 0}}, mask = {.q = {0, 0}};
        memcpy(&from, small ? s->xmm[xreg] : (void *)s->st[reg], small ? 16 : 8);
        memcpy(&mask, small ? s->xmm[rm.reg] : (void *)s->st[rm.reg & 7], small ? 16 : 8);
        uint64_t to = narrow(d, s->frame.gpr[DI]) + (d->gs ? s->gs_base : 0);
        for (unsigned i = 0; i < (small ? 16u : 8u); i++) {
            value = from.b[i];
            if (mask.b[i] & 0x80) TRY(data(d, to + i, 1, &value, true));
        }
        if (!small) { s->ftw = 0xff; s->fsw &= ~0x3800; }
        return OK;
    }
    if (op == 0x1d6) {
        if (rm.memory) STOP;
        if (to_mmx) {
            memcpy(&value, s->xmm[rm.reg], 8);
            mmx_in_use(s, reg, value);
        } else {
            memcpy(&value, s->st[rm.reg & 7], 8);
            memset(s->xmm[xreg], 0, 16);
            memcpy(s->xmm[xreg], &value, 8);
            s->ftw = 0xff;
            s->fsw &= ~0x3800;
        }
        return OK;
    }
    Lanes b = {.q = {0, 0}}, r = {.q = {0, 0}};
    if (op == 0x12a) { // two integers to two doubles: always exact
        if (rm.memory) TRY(vector_memory(d, va, &b, 8, false));
        else { memcpy(&b, s->st[rm.reg & 7], 8); s->ftw = 0xff; s->fsw &= ~0x3800; }
        for (int i = 0; i < 2; i++) r.pd[i] = b.sd[i];
        memcpy(s->xmm[xreg], &r, 16);
        return OK;
    }
    if (rm.memory) {
        if (va & 15) { d->fault = FAULT_PROTECTION; STOP; }
        TRY(vector_memory(d, va, &b, 16, false));
    } else memcpy(&b, s->xmm[rm.reg], 16);
    for (int i = 0; i < 2; i++) {
        double x = op == 0x12c ? trunc(b.pd[i]) : sse_round(b.pd[i], s->mxcsr >> 13);
        r.sd[i] = x >= -0x1p31 && x < 0x1p31 ? (int32_t)x : INT32_MIN;
        if (!(x >= -0x1p31 && x < 0x1p31)) s->mxcsr |= 1;
        else if (x != b.pd[i]) s->mxcsr |= 32;
    }
    mmx_in_use(s, reg, r.q[0]);
    return OK;
}

// MMX, and the SSE instructions that work on MMX registers: opcodes of the
// 0F map without a prefix. The registers are the low 64 bits of the x87
// registers by number; using one marks the whole x87 stack in use and
// resets its top, and EMMS empties it.
static X86Step mmx_op(Decode *d, unsigned op)
{
    X86System *s=d->cpu;
    if (s->cr0&4) STOP;
    if (s->cr0&8) return lazy_fpu(d);
    x86_x87_sync(s);
    if (op==0x177) { // EMMS
        s->ftw=0;
        return OK;
    }
    uint64_t m,imm=0;
    TRY(fetch(d,1,&m));
    Operand rm;
    TRY(modrm(d,m,&rm));
    if ((op>=0x170 && op<=0x173) || op==0x1c4 || op==0x1c5) TRY(fetch(d,1,&imm));
    unsigned reg=(m>>3)&7, other=rm.reg&7; // no REX extension for MMX registers
    uint64_t va=rm.memory ? address(d,rm)+(d->gs ? s->gs_base : 0) : 0;
    bool rexw=(d->rex&8)!=0;
    Lanes a={.q={0,0}},b={.q={0,0}},r;
    bool write=true; // to the register field
    if (op==0x12c || op==0x12d) {
        // CVTTPS2PI, CVTPS2PI: from XMM or memory to MMX.
        if (rm.memory) TRY(vector_memory(d,va,&b,8,false));
        else memcpy(&b,s->xmm[rm.reg],8);
        r.q[1]=0;
        for (int i=0;i<2;i++) {
            float from=(s->mxcsr&0x40) && fpclassify(b.f[i])==FP_SUBNORMAL ? copysignf(0,b.f[i]) : b.f[i];
            double value=op==0x12c ? trunc(from) : sse_round(from,s->mxcsr>>13);
            bool fits=value>=-0x1p31 && value<0x1p31;
            r.sd[i]=fits ? (int32_t)value : INT32_MIN;
            if (!fits) s->mxcsr|=1;
            else if (value!=from) s->mxcsr|=32;
        }
    } else {
        if (op>=0x171 && op<=0x173) {
            // Shifts by an immediate work on the r/m register.
            if (rm.memory) STOP;
            unsigned kind=(m>>3)&7;
            if (kind!=2 && kind!=4 && kind!=6) STOP;
            if (kind==4 && op==0x173) STOP;
            memcpy(&a,s->st[other],8);
            a.q[0]=mmx_shift((kind==2 ? 0xd0 : kind==4 ? 0xe0 : 0xf0)|(op&3),a.q[0],imm);
            memcpy(s->st[other],&a,8);
            memset(s->st[other]+8,0xff,2);
            s->ftw=0xff;
            s->fsw&=~0x3800;
            return OK;
        }
        memcpy(&a,s->st[reg],8);
        if (op==0x16e || op==0x1c4) {
            // From a general register or memory.
            unsigned bytes=op==0x1c4 ? 2 : rexw ? 8 : 4;
            if (rm.memory) TRY(vector_memory(d,va,&b,bytes,false));
            else b.q[0]=s->frame.gpr[rm.reg];
        } else if (op==0x12a) {
            if (rm.memory) TRY(vector_memory(d,va,&b,8,false));
            else memcpy(&b,s->st[other],8);
        } else if (op==0x17e || op==0x17f || op==0x1e7 || op==0x1c5 || op==0x1d7) {
            // Stores and moves to general registers: nothing to read.
        } else if (rm.memory) TRY(vector_memory(d,va,&b,8,false));
        else memcpy(&b,s->st[other],8);
        r=a;
        switch (op) {
        case 0x12a: { // CVTPI2PS: into the low half of an XMM register
            unsigned x=reg|((d->rex&4)<<1);
            float f[2]={(float)sse_integer(b.sd[0],true,&s->mxcsr),(float)sse_integer(b.sd[1],true,&s->mxcsr)};
            if (!rm.memory) { s->ftw=0xff; s->fsw&=~0x3800; }
            memcpy(s->xmm[x],f,8);
            return OK;
        }
        case 0x160: for (int i=0;i<4;i++) { r.b[2*i]=a.b[i]; r.b[2*i+1]=b.b[i]; } break;
        case 0x161: for (int i=0;i<2;i++) { r.w[2*i]=a.w[i]; r.w[2*i+1]=b.w[i]; } break;
        case 0x162: r.d[0]=a.d[0]; r.d[1]=b.d[0]; break;
        case 0x163: for (int i=0;i<4;i++) {
                r.sb[i]=a.sw[i]>127 ? 127 : a.sw[i]<-128 ? -128 : (int8_t)a.sw[i];
                r.sb[4+i]=b.sw[i]>127 ? 127 : b.sw[i]<-128 ? -128 : (int8_t)b.sw[i];
            } break;
        case 0x164: for (int i=0;i<8;i++) r.b[i]=a.sb[i]>b.sb[i] ? 0xff : 0; break;
        case 0x165: for (int i=0;i<4;i++) r.w[i]=a.sw[i]>b.sw[i] ? 0xffff : 0; break;
        case 0x166: for (int i=0;i<2;i++) r.d[i]=a.sd[i]>b.sd[i] ? 0xffffffff : 0; break;
        case 0x167: for (int i=0;i<4;i++) {
                r.b[i]=a.sw[i]>255 ? 255 : a.sw[i]<0 ? 0 : (uint8_t)a.sw[i];
                r.b[4+i]=b.sw[i]>255 ? 255 : b.sw[i]<0 ? 0 : (uint8_t)b.sw[i];
            } break;
        case 0x168: for (int i=0;i<4;i++) { r.b[2*i]=a.b[4+i]; r.b[2*i+1]=b.b[4+i]; } break;
        case 0x169: for (int i=0;i<2;i++) { r.w[2*i]=a.w[2+i]; r.w[2*i+1]=b.w[2+i]; } break;
        case 0x16a: r.d[0]=a.d[1]; r.d[1]=b.d[1]; break;
        case 0x16b: for (int i=0;i<2;i++) { r.sw[i]=saturate16(a.sd[i]); r.sw[2+i]=saturate16(b.sd[i]); } break;
        case 0x16e: r.q[0]=rexw ? b.q[0] : b.d[0]; break;
        case 0x16f: r.q[0]=b.q[0]; break;
        case 0x170: for (int i=0;i<4;i++) r.w[i]=b.w[(imm>>(2*i))&3]; break; // PSHUFW
        case 0x174: for (int i=0;i<8;i++) r.b[i]=a.b[i]==b.b[i] ? 0xff : 0; break;
        case 0x175: for (int i=0;i<4;i++) r.w[i]=a.w[i]==b.w[i] ? 0xffff : 0; break;
        case 0x176: for (int i=0;i<2;i++) r.d[i]=a.d[i]==b.d[i] ? 0xffffffff : 0; break;
        case 0x17e: { // MOVD/MOVQ to a general register or memory
            uint64_t value=rexw ? a.q[0] : a.d[0];
            if (rm.memory) TRY(vector_memory(d,va,&value,rexw ? 8 : 4,true));
            else s->frame.gpr[rm.reg]=value;
            write=false;
            break;
        }
        case 0x17f: case 0x1e7: // MOVQ, MOVNTQ store
            if (rm.memory) TRY(vector_memory(d,va,&a,8,true));
            else if (op==0x1e7) STOP;
            else { memcpy(s->st[other],&a,8); memset(s->st[other]+8,0xff,2); }
            write=false;
            break;
        case 0x1c4: r.w[imm&3]=b.w[0]; break; // PINSRW
        case 0x1c5: // PEXTRW from the r/m register to the general register in reg
            if (rm.memory) STOP;
            memcpy(&b,s->st[other],8);
            s->frame.gpr[reg|((d->rex&4)<<1)]=b.w[imm&3];
            write=false;
            break;
        case 0x1d1: case 0x1d2: case 0x1d3: case 0x1e1: case 0x1e2: case 0x1f1: case 0x1f2: case 0x1f3:
            r.q[0]=mmx_shift(op,a.q[0],b.q[0]); break;
        case 0x1d4: r.q[0]=a.q[0]+b.q[0]; break;
        case 0x1d5: for (int i=0;i<4;i++) r.w[i]=(uint16_t)(a.sw[i]*b.sw[i]); break;
        case 0x1d7: { // PMOVMSKB
            if (rm.memory) STOP;
            memcpy(&b,s->st[other],8);
            unsigned bits=0;
            for (int i=0;i<8;i++) bits|=(unsigned)(b.b[i]>>7)<<i;
            s->frame.gpr[reg|((d->rex&4)<<1)]=bits;
            write=false;
            break;
        }
        case 0x1d8: for (int i=0;i<8;i++) r.b[i]=a.b[i]>b.b[i] ? (uint8_t)(a.b[i]-b.b[i]) : 0; break;
        case 0x1d9: for (int i=0;i<4;i++) r.w[i]=a.w[i]>b.w[i] ? (uint16_t)(a.w[i]-b.w[i]) : 0; break;
        case 0x1da: for (int i=0;i<8;i++) r.b[i]=a.b[i]<b.b[i] ? a.b[i] : b.b[i]; break;
        case 0x1db: r.q[0]=a.q[0]&b.q[0]; break;
        case 0x1dc: for (int i=0;i<8;i++) r.b[i]=a.b[i]+b.b[i]>255 ? 255 : (uint8_t)(a.b[i]+b.b[i]); break;
        case 0x1dd: for (int i=0;i<4;i++) r.w[i]=a.w[i]+b.w[i]>65535 ? 65535 : (uint16_t)(a.w[i]+b.w[i]); break;
        case 0x1de: for (int i=0;i<8;i++) r.b[i]=a.b[i]>b.b[i] ? a.b[i] : b.b[i]; break;
        case 0x1df: r.q[0]=~a.q[0]&b.q[0]; break;
        case 0x1e0: for (int i=0;i<8;i++) r.b[i]=(uint8_t)((a.b[i]+b.b[i]+1)>>1); break;
        case 0x1e3: for (int i=0;i<4;i++) r.w[i]=(uint16_t)((a.w[i]+b.w[i]+1)>>1); break;
        case 0x1e4: for (int i=0;i<4;i++) r.w[i]=(uint16_t)(((uint32_t)a.w[i]*b.w[i])>>16); break;
        case 0x1e5: for (int i=0;i<4;i++) r.w[i]=(uint16_t)((a.sw[i]*b.sw[i])>>16); break;
        case 0x1e8: for (int i=0;i<8;i++) { int v=a.sb[i]-b.sb[i]; r.sb[i]=v>127 ? 127 : v<-128 ? -128 : (int8_t)v; } break;
        case 0x1e9: for (int i=0;i<4;i++) r.sw[i]=saturate16(a.sw[i]-b.sw[i]); break;
        case 0x1ea: for (int i=0;i<4;i++) r.sw[i]=a.sw[i]<b.sw[i] ? a.sw[i] : b.sw[i]; break;
        case 0x1eb: r.q[0]=a.q[0]|b.q[0]; break;
        case 0x1ec: for (int i=0;i<8;i++) { int v=a.sb[i]+b.sb[i]; r.sb[i]=v>127 ? 127 : v<-128 ? -128 : (int8_t)v; } break;
        case 0x1ed: for (int i=0;i<4;i++) r.sw[i]=saturate16(a.sw[i]+b.sw[i]); break;
        case 0x1ee: for (int i=0;i<4;i++) r.sw[i]=a.sw[i]>b.sw[i] ? a.sw[i] : b.sw[i]; break;
        case 0x1ef: r.q[0]=a.q[0]^b.q[0]; break;
        case 0x1f4: r.q[0]=(uint64_t)a.d[0]*b.d[0]; break;
        case 0x1f5: for (int i=0;i<2;i++) r.sd[i]=a.sw[2*i]*b.sw[2*i]+a.sw[2*i+1]*b.sw[2*i+1]; break;
        case 0x1f6: { // PSADBW
            unsigned sum=0;
            for (int i=0;i<8;i++) sum+=(unsigned)(a.b[i]>b.b[i] ? a.b[i]-b.b[i] : b.b[i]-a.b[i]);
            r.q[0]=sum;
            break;
        }
        case 0x1f8: for (int i=0;i<8;i++) r.b[i]=(uint8_t)(a.b[i]-b.b[i]); break;
        case 0x1f9: for (int i=0;i<4;i++) r.w[i]=(uint16_t)(a.w[i]-b.w[i]); break;
        case 0x1fa: for (int i=0;i<2;i++) r.d[i]=a.d[i]-b.d[i]; break;
        case 0x1fb: r.q[0]=a.q[0]-b.q[0]; break;
        case 0x1fc: for (int i=0;i<8;i++) r.b[i]=(uint8_t)(a.b[i]+b.b[i]); break;
        case 0x1fd: for (int i=0;i<4;i++) r.w[i]=(uint16_t)(a.w[i]+b.w[i]); break;
        case 0x1fe: for (int i=0;i<2;i++) r.d[i]=a.d[i]+b.d[i]; break;
        default: STOP; // MASKMOVQ and the rest
        }
    }
    if (write) {
        memcpy(s->st[reg],&r,8);
        memset(s->st[reg]+8,0xff,2);
    }
    s->ftw=0xff;
    s->fsw&=~0x3800;
    return OK;
}

static X86Step vector_fp(Decode *d,unsigned op,bool small,bool repeat,bool f2,
                         Operand rm,unsigned reg,uint64_t va,unsigned shuffle)
{
    X86System *s=d->cpu;
    uint8_t *dst=s->xmm[reg],src[16];
    if (op==0x152 || op==0x153) {
        if (small || f2) STOP;
        unsigned bytes=repeat ? 4 : 16;
        if (rm.memory) {
            if (!repeat && (va&15)) STOP;
            TRY(vector_memory(d,va,src,bytes,false));
        } else memcpy(src,s->xmm[rm.reg],bytes);
        for (unsigned i=0;i<bytes;i+=4) {
            float x;
            memcpy(&x,src+i,4);
            if (fabsf(x)<0x1p-126f) x=copysignf(0,x);
            float r=op==0x153 ? 1.0f/x : 1.0f/sqrtf(x);
            if (fabsf(r)<0x1p-126f) r=copysignf(0,r);
            memcpy(dst+i,&r,4);
        }
        return OK;
    }
    if (!f2 && !repeat && (op==0x151 || op==0x158 || op==0x159 || (op>=0x15c && op<=0x15f))) {
        if ((s->mxcsr & 0x1f80)!=0x1f80 || (rm.memory && (va&15))) STOP;
        if (rm.memory) TRY(vector_memory(d,va,src,16,false));
        else memcpy(src,s->xmm[rm.reg],16);
        for (int i=0;i<16;i+=small ? 8 : 4) {
            double a,b;
            if (small) {
                memcpy(&a,dst+i,8);
                memcpy(&b,src+i,8);
            } else {
                float x,y;
                memcpy(&x,dst+i,4);
                memcpy(&y,src+i,4);
                a=x; b=y;
            }
            a=sse_math(op,!small,a,b,&s->mxcsr);
            if (small) memcpy(dst+i,&a,8);
            else { float x=a; memcpy(dst+i,&x,4); }
        }
        return OK;
    }
    if (op==0x17c || op==0x17d || op==0x1d0) {
        if ((!small && !f2) || repeat || (s->mxcsr&0x1f80)!=0x1f80) STOP;
        if (rm.memory) {
            if (va&15) STOP;
            TRY(vector_memory(d,va,src,16,false));
        } else memcpy(src,s->xmm[rm.reg],16);
        uint8_t pair[32];
        memcpy(pair,dst,16); memcpy(pair+16,src,16);
        unsigned n=small ? 8 : 4;
        for (unsigned i=0;i<16;i+=n) {
            unsigned a=op==0x1d0 ? i : 2*i, b=op==0x1d0 ? i+16 : a+n;
            unsigned fn=(op==0x17c || (op==0x1d0 && i&n)) ? 0x158 : 0x15c;
            if (small) {
                double x,y;
                memcpy(&x,pair+a,n); memcpy(&y,pair+b,n);
                x=sse_math(fn,false,x,y,&s->mxcsr);
                memcpy(dst+i,&x,n);
            } else {
                float x,y;
                memcpy(&x,pair+a,n); memcpy(&y,pair+b,n);
                x=sse_math(fn,true,x,y,&s->mxcsr);
                memcpy(dst+i,&x,n);
            }
        }
        return OK;
    }
    if (op==0x1c2 && !repeat && !f2) {
        if (rm.memory) {
            if (va&15) STOP;
            TRY(vector_memory(d,va,src,16,false));
        } else memcpy(src,s->xmm[rm.reg],16);
        for (unsigned i=0;i<16;i+=small ? 8 : 4) {
            double x,y;
            if (small) { memcpy(&x,dst+i,8); memcpy(&y,src+i,8); }
            else { float a,b; memcpy(&a,dst+i,4); memcpy(&b,src+i,4); x=a; y=b; }
            x=sse_input(x,!small,s->mxcsr); y=sse_input(y,!small,s->mxcsr);
            unsigned cmp=shuffle&3;
            bool match=cmp==0 ? x==y : cmp==1 ? x<y : cmp==2 ? x<=y : __builtin_isunordered(x,y);
            memset(dst+i,match^!!(shuffle&4) ? 255 : 0,small ? 8 : 4);
        }
        return OK;
    }
    if (op==0x15b || (op==0x1e6 && !repeat) || (op==0x15a && !repeat && !f2)) {
        if ((s->mxcsr&0x1f80)!=0x1f80 || (op==0x15b && f2) ||
            (op==0x1e6 && !f2 && !small)) STOP;
        unsigned n=(op==0x15a && !small) ? 8 : 16;
        if (rm.memory) {
            if (n==16 && (va&15)) STOP;
            TRY(vector_memory(d,va,src,n,false));
        } else memcpy(src,s->xmm[rm.reg],n);
        memset(dst,0,16);
        for (unsigned i=0;i<(op==0x15b ? 4u : 2u);i++) {
            if (op==0x15b && !small && !repeat) {
                int32_t v; memcpy(&v,src+i*4,4);
                float f=sse_integer(v,true,&s->mxcsr); memcpy(dst+i*4,&f,4);
                continue;
            }
            double v;
            if ((op==0x15a && small) || op==0x1e6) memcpy(&v,src+i*8,8);
            else { float f; memcpy(&f,src+i*4,4); v=f; }
            if (op==0x15a) {
                v=sse_math(0x15a,!small,0,v,&s->mxcsr);
                if (small) { float f=v; memcpy(dst+i*4,&f,4); }
                else memcpy(dst+i*8,&v,8);
            } else {
                if ((s->mxcsr&64) && fabs(v)<(op==0x15b ? 0x1p-126 : 0x1p-1022)) v=0;
                double r=sse_round(v,(repeat || (op==0x1e6 && small)) ? 3 : s->mxcsr>>13);
                bool valid=r>=-0x1p31 && r<0x1p31;
                int32_t result=valid ? (int32_t)r : INT32_MIN;
                if (!valid) s->mxcsr|=1;
                else if (r!=v) s->mxcsr|=32;
                memcpy(dst+i*4,&result,4);
            }
        }
        return OK;
    }
    if (op==0x1e6 && repeat) {
        int32_t lanes[2];
        if (rm.memory) TRY(vector_memory(d,va,lanes,8,false));
        else memcpy(lanes,s->xmm[rm.reg],8);
        double output[2]={lanes[0],lanes[1]};
        memcpy(dst,output,16);
        return OK;
    }
    if (f2 || (repeat && (op < 0x16f || op==0x1c2)) || op == 0x12e || op == 0x12f) {
        // Scalar conversions honor the guest rounding mode without changing the host FP environment.
        if ((s->mxcsr & 0x1f80) != 0x1f80) STOP;
        bool single = repeat || (!small && !f2);
        unsigned n = single ? 4 : 8;
        double x,y;
        float xf,yf;
        if (single) { memcpy(&xf,dst,4); x=xf; }
        else memcpy(&x,dst,8);
        if (op == 0x12a) {
            uint64_t v;
            if (rm.memory) TRY(data(d,va,d->rex & 8 ? 8 : 4,&v,false));
            else v=s->frame.gpr[rm.reg];
            int64_t sv = d->rex & 8 ? (int64_t)v : (int32_t)v;
            x=sse_integer(sv,single,&s->mxcsr);
        } else {
            if (op == 0x111) {
                if (rm.memory) return vector_memory(d,va,dst,n,true);
                memmove(s->xmm[rm.reg],dst,n);
                return OK;
            }
            if (rm.memory) TRY(vector_memory(d,va,src,n,false));
            else memcpy(src,s->xmm[rm.reg],n);
            if (single) { memcpy(&yf,src,4); y=yf; }
            else memcpy(&y,src,8);
            switch (op) {
            case 0x110: memcpy(dst,src,n); if (rm.memory) memset(dst+n,0,16-n); return OK;
            case 0x1c2: {
                x=sse_input(x,single,s->mxcsr); y=sse_input(y,single,s->mxcsr);
                unsigned cmp = shuffle & 3;
                bool result = cmp == 0 ? x==y : cmp == 1 ? x<y : cmp == 2 ? x<=y :
                              __builtin_isunordered(x,y);
                memset(dst,(result ^ !!(shuffle&4)) ? 255 : 0,n);
                return OK;
            }
            case 0x151: case 0x158: case 0x159: case 0x15a:
            case 0x15c: case 0x15d: case 0x15e: case 0x15f:
                x=sse_math(op,single,x,y,&s->mxcsr);
                if (op==0x15a) single=!single;
                break;
            case 0x12d: case 0x12c: {
                if ((s->mxcsr & 64) && fabs(y)<(single ? 0x1p-126 : 0x1p-1022)) y=0;
                double original=y;
                y=sse_round(y,op==0x12c ? 3 : s->mxcsr>>13);
                double limit = (d->rex & 8) ? 0x1p63 : 0x1p31;
                if (!(y>=-limit && y<limit)) s->mxcsr |= 1;
                else if (y!=original) s->mxcsr |= 32;
                if (d->rex & 8) s->frame.gpr[reg] = y>=-0x1p63 && y<0x1p63 ? (int64_t)y : INT64_MIN;
                else s->frame.gpr[reg] = (uint32_t)(y>=-0x1p31 && y<0x1p31 ? (int32_t)y : INT32_MIN);
                return OK;
            }
            case 0x12e: case 0x12f:
                x=sse_input(x,single,s->mxcsr); y=sse_input(y,single,s->mxcsr);
                s->frame.rflags = (s->frame.rflags & ~UINT64_C(0x8d5)) |
                    (x > y ? 0 : x == y ? ZF : x < y ? CF : CF|PF|ZF);
                return OK;
            default: STOP;
            }
        }
        if (single) { xf=x; memcpy(dst,&xf,4); }
        else memcpy(dst,&x,8);
        return OK;
    }
    STOP;
}

// The compiler has already consumed prefixes, ModRM and any immediate.
// Only floating point operations use the rounding-aware helper.
bool x86_block_fp(X86System *s,X86Memory *mem,uint64_t va,unsigned code, X86Step *failure)
{
    if (!(s->cr4&512) || (s->cr0&12)) return false;
    Decode d={.mem=mem,.cpu=s,.scalar=true,.rex=(code>>12)&8};
    Operand rm={.memory=!!(code&(1u<<24)),.reg=(code>>16)&15};
#ifdef __aarch64__
    uint64_t saved_fpsr;
    __asm__ volatile("mrs %0,fpsr" : "=r"(saved_fpsr));
#endif
    *failure=vector_fp(&d,code&511,code&512,code&1024,code&2048,
                      rm,(code>>20)&15,va,(code>>25)&7);
#ifdef __aarch64__
    __asm__ volatile("msr fpsr,%0" :: "r"(saved_fpsr));
#endif
    return !failure->status;
}

static X86Step vector_op(Decode *d, unsigned op, bool small, bool repeat, bool f2)
{
    X86System *s = d->cpu;
    if (!(s->cr4 & 512) || (s->cr0 & 4) || ((small && (repeat || f2)) || (repeat && f2))) STOP;
    if (s->cr0 & 8) return lazy_fpu(d);
    uint64_t m;
    TRY(fetch(d, 1, &m));
    Operand rm;
    TRY(modrm(d, m, &rm));
    unsigned reg = ((m >> 3) & 7) | ((d->rex & 4) << 1);
    uint8_t *dst = s->xmm[reg], src[16];
    uint64_t shuffle = 0;
    if (op == 0x1c2 || op == 0x13a) TRY(fetch(d,1,&shuffle));
    if (op==0x170 && (f2 || repeat)) {
        TRY(fetch(d,1,&shuffle));
        if (rm.memory) {
            uint64_t va=address(d,rm)+(d->gs ? s->gs_base : 0);
            if (va&15) STOP;
            TRY(vector_memory(d,va,src,16,false));
        } else memcpy(src,s->xmm[rm.reg],16);
        unsigned at=repeat ? 8 : 0;
        memcpy(dst,src,16);
        for (unsigned i=0;i<4;i++) memcpy(dst+at+2*i,src+at+2*((shuffle>>(2*i))&3),2);
        return OK;
    }
    if (op == 0x1c6 || op == 0x170) {
        if ((op==0x170 && !small) || repeat || f2) STOP;
        TRY(fetch(d,1,&shuffle));
    }
    uint64_t va = address(d,rm) + (d->gs ? s->gs_base : 0);
    if (!f2 && !repeat && (op==0x151 || op==0x158 || op==0x159 || (op>=0x15c && op<=0x15f)))
        return vector_fp(d,op,small,repeat,f2,rm,reg,va,shuffle);
    if (op==0x112 || op==0x113 || op==0x116 || op==0x117) {
        bool high=op>=0x116;
        if (op&1) {
            if (!rm.memory || f2 || repeat) STOP;
            return vector_memory(d,va,dst+(high?8:0),8,true);
        }
        if ((f2&&high) || (small&&!rm.memory)) STOP;
        if (rm.memory) TRY(vector_memory(d,va,src,repeat ? 16 : 8,false));
        else memcpy(src,s->xmm[rm.reg],16);
        if (f2) {
            memcpy(dst,src,8);
            memcpy(dst+8,src,8);
        } else if (repeat) {
            for (int i=0;i<4;i++) memcpy(dst+4*i,src+4*((i&2)+high),4);
        } else memcpy(dst+(high ? 8 : 0),src+(!rm.memory && !high ? 8 : 0),8);
        return OK;
    }
    if (op==0x1c5 || op==0x1c4) {
        if (!small) STOP;
        TRY(fetch(d,1,&shuffle));
        unsigned at=(shuffle&7)*2;
        uint64_t v=0;
        if (op==0x1c5) {
            if (rm.memory) STOP;
            memcpy(&v,s->xmm[rm.reg]+at,2);
            s->frame.gpr[reg]=v;
        } else {
            TRY(access_op(d,rm,2,&v,false));
            memcpy(dst+at,&v,2);
        }
        return OK;
    }
    if (op==0x17c || op==0x17d || op==0x1d0)
        return vector_fp(d,op,small,repeat,f2,rm,reg,va,shuffle);
    if (op==0x152 || op==0x153) return vector_fp(d,op,small,repeat,f2,rm,reg,va,0);
    if (op==0x150) {
        if (rm.memory || repeat || f2) STOP;
        unsigned n=small ? 8 : 4, mask=0;
        for (unsigned i=0;i<16/n;i++) mask|=(s->xmm[rm.reg][(i+1)*n-1]>>7)<<i;
        s->frame.gpr[reg]=mask;
        return OK;
    }
    if (op==0x1c2 || op==0x15b || op==0x1e6 || op==0x15a || f2 ||
        (repeat && op<0x16f) || op==0x12e || op==0x12f)
        return vector_fp(d,op,small,repeat,f2,rm,reg,va,shuffle);
    if (small && op>=0x171 && op<=0x173 && !rm.memory &&
        (reg==2 || reg==6 || (reg==4 && op!=0x173))) {
        uint64_t count;
        TRY(fetch(d,1,&count));
        unsigned n=2u<<(op-0x171);
        for (unsigned i=0;i<16;i+=n) {
            uint8_t *lane=s->xmm[rm.reg]+i;
            uint64_t a=0;
            memcpy(&a,lane,n);
            if (reg==4) {
                int32_t v=n==2 ? (int16_t)a : (int32_t)a;
                a=v>>(count<32 ? count : 31);
            } else a=count>=n*8 ? 0 : reg==2 ? a>>count : a<<count;
            memcpy(lane,&a,n);
        }
        return OK;
    }
    if (small && op == 0x173 && !rm.memory && (reg == 3 || reg == 7)) {
        uint64_t count;
        TRY(fetch(d,1,&count));
        uint8_t *v = s->xmm[rm.reg];
        if (count >= 16) memset(v,0,16);
        else if (reg == 3) {
            memmove(v,v+count,16-count);
            memset(v+16-count,0,count);
        } else {
            memmove(v+count,v,16-count);
            memset(v,0,count);
        }
        return OK;
    }
    if (small && (op == 0x16e || op == 0x17e)) {
        unsigned n = d->rex & 8 ? 8 : 4;
        uint64_t v = 0;
        if (op == 0x17e) {
            memcpy(&v,dst,n);
            return access_op(d,rm,n,&v,true);
        }
        TRY(access_op(d,rm,n,&v,false));
        memset(dst,0,16);
        memcpy(dst,&v,n);
        return OK;
    }
    if ((small && op == 0x1d6) || (repeat && op == 0x17e)) {
        bool store = op == 0x1d6;
        if (store && rm.memory) return vector_memory(d,va,dst,8,true);
        if (rm.memory) TRY(vector_memory(d,va,src,8,false));
        else memcpy(src,store ? dst : s->xmm[rm.reg],8);
        if (store) dst = s->xmm[rm.reg];
        memcpy(dst,src,8);
        memset(dst+8,0,8);
        return OK;
    }
    if (op==0x1e7 || op==0x12b) {
        if (!rm.memory || (va&15) || repeat || (op==0x1e7 && !small)) STOP;
        // No separate write-combining buffer in the single-owner memory model.
        return vector_memory(d,va,dst,16,true);
    }
    bool unaligned = op == 0x110 || op == 0x111 || ((op == 0x16f || op == 0x17f) && repeat);
    if (!small && !repeat && (op < 0x154 || op > 0x157) && op != 0x110 && op != 0x111 && op != 0x128 && op != 0x129 && op != 0x1c6 && op!=0x114 && op!=0x115) STOP;
    if (repeat && op != 0x16f && op != 0x17f) STOP;
    if (rm.memory && (va & 15) && !unaligned) STOP;
    if (op == 0x17f || op == 0x111 || op == 0x129) {
        if (rm.memory) return vector_memory(d,va,dst,16,true);
        memmove(s->xmm[rm.reg],dst,16);
        return OK;
    }
    if (op == 0x1d7 && rm.memory) STOP;
    if (rm.memory) TRY(vector_memory(d,va,src,16,false));
    else memcpy(src,s->xmm[rm.reg],16);
    switch (op) {
    case 0x110: case 0x128: case 0x16f: memcpy(dst,src,16); break;
    case 0x114: case 0x115:
    case 0x160: case 0x161: case 0x162: case 0x16c:
    case 0x168: case 0x169: case 0x16a: case 0x16d: {
        unsigned n=op<0x160 ? (small ? 8 : 4) : op>=0x16c ? 8 : 1u<<(op&3);
        unsigned start=(op<0x160 || op>=0x16c ? op&1 : op&8) ? 8 : 0;
        uint8_t orig[8];
        memcpy(orig,dst+start,8);
        for (unsigned i=0;i<8;i+=n) {
            memcpy(dst+2*i,orig+i,n);
            memcpy(dst+2*i+n,src+start+i,n);
        }
        break;
    }
    case 0x163: case 0x167: case 0x16b: {
        uint8_t orig[32];
        memcpy(orig,dst,16);
        memcpy(orig+16,src,16);
        unsigned n=op==0x16b ? 2 : 1;
        int min=op==0x16b ? -32768 : op==0x167 ? 0 : -128;
        int max=op==0x16b ? 32767 : op==0x167 ? 255 : 127;
        for (unsigned i=0;i<16;i+=n) {
            int32_t a;
            if (n==2) memcpy(&a,orig+2*i,4);
            else { int16_t b; memcpy(&b,orig+2*i,2); a=b; }
            a=a<min ? min : a>max ? max : a;
            memcpy(dst+i,&a,n);
        }
        break;
    }
    case 0x1ea: case 0x1ee: case 0x1d5: case 0x1e5: case 0x1e4:
        for (int i=0;i<16;i+=2) {
            int16_t a,b;
            memcpy(&a,dst+i,2); memcpy(&b,src+i,2);
            if (op==0x1ea) a=a<b ? a : b;
            else if (op==0x1ee) a=a>b ? a : b;
            else if (op==0x1d5) a=a*b;
            else if (op==0x1e5) a=(a*b)>>16;
            else a=((uint32_t)(uint16_t)a*(uint16_t)b)>>16;
            memcpy(dst+i,&a,2);
        }
        break;
    case 0x1e8: case 0x1e9: case 0x1ec: case 0x1ed: {
        unsigned n=1+(op&1);
        int limit=n==1 ? 128 : 32768;
        for (unsigned i=0;i<16;i+=n) {
            uint16_t x=0,y=0;
            memcpy(&x,dst+i,n);
            memcpy(&y,src+i,n);
            int a=n==1 ? (int8_t)x : (int16_t)x;
            int b=n==1 ? (int8_t)y : (int16_t)y;
            int sum=op&4 ? a+b : a-b;
            x=sum < -limit ? -limit : sum>=limit ? limit-1 : sum;
            memcpy(dst+i,&x,n);
        }
        break;
    }
    case 0x1da: case 0x1de: case 0x1e0: case 0x1d8: case 0x1dc:
        for (int i=0;i<16;i++) {
            int a=dst[i], b=src[i];
            dst[i]=op==0x1da ? (a<b ? a : b) :
                   op==0x1de ? (a>b ? a : b) :
                   op==0x1e0 ? (a+b+1)/2 :
                   op==0x1d8 ? (a>b ? a-b : 0) : (a+b>255 ? 255 : a+b);
        }
        break;
    case 0x1d9: case 0x1dd: case 0x1e3:
        for (int i=0;i<16;i+=2) {
            uint16_t a,b;
            memcpy(&a,dst+i,2); memcpy(&b,src+i,2);
            a=op==0x1e3 ? (a+b+1)/2 : op==0x1d9 ? (a>b ? a-b : 0) : (a+b>65535 ? 65535 : a+b);
            memcpy(dst+i,&a,2);
        }
        break;
    case 0x1f6: // PSADBW: two sums of eight absolute differences
        for (int half=0;half<16;half+=8) {
            uint64_t sum=0;
            for (int i=0;i<8;i++) sum+=(uint64_t)(dst[half+i]>src[half+i] ? dst[half+i]-src[half+i] : src[half+i]-dst[half+i]);
            memcpy(dst+half,&sum,8);
        }
        break;
    case 0x1f5: {
        for (int i=0;i<16;i+=4) {
            int16_t a[2],b[2];
            memcpy(a,dst+i,4);
            memcpy(b,src+i,4);
            uint32_t result=(uint32_t)(a[0]*b[0])+(uint32_t)(a[1]*b[1]);
            memcpy(dst+i,&result,4);
        }
        break;
    }
    case 0x1f4: {
        for (unsigned i=0;i<16;i+=8) {
            uint32_t a,b;
            memcpy(&a,dst+i,4);
            memcpy(&b,src+i,4);
            uint64_t result=(uint64_t)a*b;
            memcpy(dst+i,&result,8);
        }
        break;
    }
    case 0x1f1: case 0x1f2: case 0x1f3:
    case 0x1e1: case 0x1e2:
    case 0x1d1: case 0x1d2: case 0x1d3: {
        uint64_t count;
        memcpy(&count,src,8);
        unsigned n=1u<<(op&3);
        for (unsigned i=0;i<16;i+=n) {
            uint64_t lane=0;
            memcpy(&lane,dst+i,n);
            if ((op&0xf0)==0xe0) {
                int32_t v=n==2 ? (int16_t)lane : (int32_t)lane;
                lane=v>>(count<32 ? count : 31);
            } else lane=count>=8*n ? 0 : op>=0x1f1 ? lane<<count : lane>>count;
            memcpy(dst+i,&lane,n);
        }
        break;
    }
    case 0x13a: {
        uint8_t pair[48] = {0};
        memcpy(pair,src,16);
        memcpy(pair+16,dst,16);
        memcpy(dst,pair+(shuffle<32 ? shuffle : 32),16);
        break;
    }
    case 0x1c6:
        if (small) {
            if (shuffle&1) memcpy(dst,dst+8,8);
            memcpy(dst+8,src+((shuffle&2)*4),8);
        } else {
            uint8_t orig[16];
            memcpy(orig,dst,16);
            for (int i=0;i<4;i++) memcpy(dst+4*i,(i<2 ? orig : src)+4*((shuffle>>(2*i))&3),4);
        }
        break;
    case 0x170:
        for (unsigned j=0;j<4;j++) memcpy(dst+4*j,src+4*((shuffle>>(2*j))&3),4);
        break;
    case 0x1d7: {
        unsigned mask = 0;
        for (unsigned j=0; j<16; j++) mask |= (src[j] >> 7) << j;
        s->frame.gpr[reg] = mask;
        break;
    }
    case 0x1fc: case 0x1fd: case 0x1fe: case 0x1d4:
    case 0x1f8: case 0x1f9: case 0x1fa: case 0x1fb:
    case 0x164: case 0x165: case 0x166:
    case 0x174: case 0x175: case 0x176: {
        unsigned n=op==0x1d4 ? 8 : 1u<<(op&3);
        for (unsigned i=0;i<16;i+=n) {
            uint64_t a=0,b=0;
            memcpy(&a,dst+i,n); memcpy(&b,src+i,n);
            uint64_t sign=UINT64_C(1)<<(8*n-1);
            a=op<=0x166 ? ((a^sign)>(b^sign) ? UINT64_MAX : 0) :
              op<=0x176 ? (a==b ? UINT64_MAX : 0) :
              op>=0x1f8 && op<=0x1fb ? a-b : a+b;
            memcpy(dst+i,&a,n);
        }
        break;
    }
    case 0x157: case 0x1ef: for (int i=0;i<16;i++) dst[i] ^= src[i]; break;
    case 0x156: case 0x1eb: for (int i=0;i<16;i++) dst[i] |= src[i]; break;
    case 0x154: case 0x1db: for (int i=0;i<16;i++) dst[i] &= src[i]; break;
    case 0x155: case 0x1df: for (int i=0;i<16;i++) dst[i] = ~dst[i]&src[i]; break;
    default: STOP;
    }
    return OK;
}

// x87 data is kept in the guest's 80-bit format even on arm64, where
// the host long double has a 53-bit significand.
static PT_NO_SIMD void extended_from_double(uint8_t out[10], uint64_t bits)
{
    uint16_t exponent = (bits >> 52) & 2047;
    uint64_t mantissa = bits << 12 >> 1;
    if (exponent) {
        mantissa |= UINT64_C(1)<<63;
        exponent = exponent == 2047 ? 32767 : exponent + 16383-1023;
    } else if (mantissa) {
        unsigned shift = __builtin_clzll(mantissa);
        mantissa <<= shift;
        exponent = 16383 - 1022 - shift;
    }
    exponent |= (bits >> 48) & 32768;
    memcpy(out,&mantissa,8);
    memcpy(out+8,&exponent,2);
}

static PT_NO_SIMD void extended_from_single(uint8_t out[10], uint32_t bits)
{
    uint16_t exponent = (bits >> 23) & 255;
    uint64_t mantissa = ((uint64_t)(bits & 0x7fffffu)) << 40;
    if (exponent) {
        mantissa |= UINT64_C(1)<<63;
        exponent = exponent == 255 ? 32767 : exponent + 16383-127;
        if (exponent == 32767 && (mantissa << 1)) mantissa |= UINT64_C(1)<<62;
    } else if (mantissa) {
        unsigned shift = __builtin_clzll(mantissa);
        mantissa <<= shift;
        exponent = 16383 - 126 - shift;
    }
    exponent |= (uint16_t)((bits >> 16) & 32768);
    memcpy(out,&mantissa,8);
    memcpy(out+8,&exponent,2);
}

static PT_NO_SIMD void extended_from_int32(uint8_t out[10], int32_t v)
{
    uint64_t mantissa = 0;
    uint16_t exponent = 0;
    if (v) {
        uint32_t mag = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
        unsigned lz = (unsigned)__builtin_clz(mag);
        mantissa = (uint64_t)mag << (32 + lz);
        exponent = (uint16_t)((16383 + 31 - lz) | (v < 0 ? 32768u : 0u));
    }
    memcpy(out,&mantissa,8);
    memcpy(out+8,&exponent,2);
}

static PT_NO_SIMD void extended_from_int64(uint8_t out[10], int64_t v)
{
    uint64_t mantissa = 0;
    uint16_t exponent = 0;
    if (v) {
        uint64_t mag = v < 0 ? 0u - (uint64_t)v : (uint64_t)v;
        unsigned lz = (unsigned)__builtin_clzll(mag);
        mantissa = mag << lz;
        exponent = (uint16_t)((16383 + 63 - lz) | (v < 0 ? 32768u : 0u));
    }
    memcpy(out,&mantissa,8);
    memcpy(out+8,&exponent,2);
}

static PT_NO_SIMD bool extended_to_double(uint64_t *bits, const uint8_t in[10])
{
    uint16_t exponent;
    uint64_t mantissa;
    memcpy(&mantissa,in,8);
    memcpy(&exponent,in+8,2);
    *bits = ((uint64_t)exponent & 32768)<<48;
    exponent &= 32767;
    if (!exponent && !mantissa) return true;
    if (!(mantissa >> 63)) return false;
    if (exponent == 32767) {
        *bits |= UINT64_C(0x7ff0000000000000) | ((mantissa << 1) >> 12);
        if (mantissa<<1) *bits |= UINT64_C(1)<<51;
        return true;
    }
    int e = (int)exponent - 16383 + 1023;
    if (e >= 2047) return false;
    if (e < -52) return true;
    unsigned shift = e > 0 ? 11 : 12-e;
    __uint128_t m = mantissa;
    uint64_t rounded = (m + (((__uint128_t)1 << (shift-1))-1) + ((m>>shift)&1)) >> shift;
    *bits |= (e>0 ? (uint64_t)(e-1)<<52 : 0) + rounded;
    return true;
}

// Round once from the explicit 64-bit significand to binary32. Going
// through double loses the sticky bit just above a single-precision tie.
static PT_NO_SIMD bool extended_single(const uint8_t *x, unsigned rc, uint32_t *bits, uint16_t *flags)
{
    uint64_t m;
    uint16_t se;
    memcpy(&m,x,8);
    memcpy(&se,x+8,2);
    unsigned sign=se>>15, exp=se&32767;
    *bits=sign<<31;
    *flags=0;
    if (!exp && !m) return true;
    if (exp && !(m>>63)) return false;
    if (exp==32767) {
        *bits|=0x7f800000;
        if (m<<1) {
            if (!(m & (1ull<<62))) *flags|=1;
            *bits|=0x400000 | ((m>>40)&0x7fffff);
        }
        return true;
    }
    int e=(int)exp-16383+127;
    unsigned shift=40+(e<1 ? 1-e : 0);
    uint32_t q=shift>=64 ? 0 : m>>shift;
    uint64_t rest=shift>=64 ? m : m & ((1ull<<shift)-1);
    uint64_t half=shift>64 ? 0 : 1ull<<(shift-1);
    bool away=rc==(sign ? 1u : 2u);
    bool up=rc==0 ? half && (rest>half || (rest==half && (q&1))) : away && rest;
    q+=up;
    if (e>254 || (e==254 && q==0x1000000)) {
        bool infinity=!rc || away;
        *bits|=infinity ? 0x7f800000 : 0x7f7fffff;
        *flags=0x28 | (infinity ? 0x200 : 0);
    } else {
        *bits|=(e>0 ? (unsigned)(e-1)<<23 : 0)+q;
        if (rest) *flags=0x20 | (up ? 0x200 : 0) | (q<0x800000 ? 0x10 : 0);
    }
    return true;
}

// Normal finite extended multiply, full precision and nearest-even rounding.
static PT_NO_SIMD bool extended_mul(uint8_t *x, const uint8_t *y)
{
    uint64_t a,b;
    uint16_t ax,bx;
    memcpy(&a,x,8); memcpy(&b,y,8);
    memcpy(&ax,x+8,2); memcpy(&bx,y+8,2);
    int ea = ax&32767, eb = bx&32767;
    if (ea==32767 || eb==32767) return false;
    uint16_t result = (ax^bx)&32768;
    uint64_t rounded = 0;
    if (a && b) {
        if (!(a>>63) || !(b>>63)) return false;
        __uint128_t value = (__uint128_t)a*b;
        uint64_t hi = (uint64_t)(value>>64), lo = (uint64_t)value;
        unsigned high = (unsigned)(hi>>63);
        int exp = ea+eb-16383+(int)high;
        if (high) {
            rounded = hi;
            if (lo>(UINT64_C(1)<<63) || (lo==(UINT64_C(1)<<63) && (rounded&1))) {
                if (!++rounded) { rounded = UINT64_C(1)<<63; exp++; }
            }
        } else {
            rounded = (hi<<1) | (lo>>63);
            uint64_t rem = lo & ((UINT64_C(1)<<63)-1);
            if (rem>(UINT64_C(1)<<62) || (rem==(UINT64_C(1)<<62) && (rounded&1))) {
                if (!++rounded) { rounded = UINT64_C(1)<<63; exp++; }
            }
        }
        if (exp<=0 || exp>=32767) return false;
        result |= (uint16_t)exp;
    }
    memcpy(x,&rounded,8); memcpy(x+8,&result,2);
    return true;
}

// Normal finite extended operands, full precision and nearest-even rounding.
static bool extended_product(uint8_t *x, const uint8_t *y, bool divide)
{
    if (!divide) return extended_mul(x,y);
    uint64_t a,b;
    uint16_t ax,bx;
    memcpy(&a,x,8); memcpy(&b,y,8);
    memcpy(&ax,x+8,2); memcpy(&bx,y+8,2);
    int ea = ax&32767, eb = bx&32767;
    if (ea==32767 || eb==32767 || !b) return false;
    uint16_t result = (ax^bx)&32768;
    uint64_t rounded = 0;
    if (a && b) {
        if (!(a>>63) || !(b>>63)) return false;
        int exp = ea-eb+16383-(a<b);
        __uint128_t value = (__uint128_t)a << (63+(a<b));
        __uint128_t divisor = b;
        rounded = value/divisor;
        __uint128_t twice = 2*(value%divisor);
        if (twice>divisor || (twice==divisor && (rounded&1))) {
            if (!++rounded) { rounded = UINT64_C(1)<<63; exp++; }
        }
        if (exp<=0 || exp>=32767) return false;
        result |= exp;
    }
    memcpy(x,&rounded,8); memcpy(x+8,&result,2);
    return true;
}

// Add normal extended values with guard, round and sticky bits. The
// precondition at the call site is round-to-nearest, extended precision.
static PT_NO_SIMD bool extended_sum(uint8_t *dst, const uint8_t *rhs, bool subtract)
{
    uint64_t x,y;
    uint16_t sx,sy;
    memcpy(&x,dst,8); memcpy(&sx,dst+8,2);
    memcpy(&y,rhs,8); memcpy(&sy,rhs+8,2);
    if (subtract) sy^=0x8000;
    int a=sx&32767, b=sy&32767;
    if (a==32767 || b==32767 || (x && !(x>>63)) || (y && !(y>>63))) return false;
    if (a<b || (a==b && x<y)) {
        uint64_t t=x; x=y; y=t;
        uint16_t sign=sx; sx=sy; sy=sign;
        int e=a; a=b; b=e;
    }
    unsigned shift=a-b;
    __uint128_t l=(__uint128_t)x<<3, r=(__uint128_t)y<<3;
    if (shift>=67) r=!!r;
    else if (shift) r=(r>>shift) | !!(r&(((__uint128_t)1<<shift)-1));
    __uint128_t z=(sx^sy)&32768 ? l-r : l+r;
    uint64_t sig=0;
    uint16_t exponent=sx&sy&32768;
    if (z) {
        if (z>>67) { z=(z>>1)|(z&1); a++; }
        else if (!(z>>66)) {
            uint64_t zhi=(uint64_t)(z>>64);
            unsigned lz=zhi ? (zhi&2 ? 1u : 2u) : 3u+(unsigned)__builtin_clzll((uint64_t)z);
            z<<=lz;
            a-=(int)lz;
        }
        sig=z>>3;
        if ((z&7)>4 || ((z&7)==4 && (sig&1))) {
            if (!++sig) { sig=UINT64_C(1)<<63; a++; }
        }
        if (a<=0 || a>=32767) return false;
        exponent=(sx&32768)|a;
    }
    memcpy(dst,&sig,8); memcpy(dst+8,&exponent,2);
    return true;
}

// The cases the fast paths above leave out, as the processor answers them
// with the exceptions masked: infinities, NaNs, a zero divisor, a result out
// of range. False for an exception the program wants to take.
static bool extended_special(X86System *s, uint8_t *x, const uint8_t *y, char kind)
{
    uint64_t a, b;
    uint16_t ax, bx;
    memcpy(&a, x, 8); memcpy(&b, y, 8);
    memcpy(&ax, x + 8, 2); memcpy(&bx, y + 8, 2);
    if (kind == '-') bx ^= 0x8000;
    int ea = ax & 32767, eb = bx & 32767;
    if ((ea && !(a >> 63)) || (eb && !(b >> 63))) return false; // no such numbers since the 387
    bool nan_a = ea == 32767 && a << 1, nan_b = eb == 32767 && b << 1;
    bool inf_a = ea == 32767 && !nan_a, inf_b = eb == 32767 && !nan_b;
    uint16_t sign = (ax ^ bx) & 0x8000, exponent = 0, raised = 0;
    uint64_t result = 0;
    const uint64_t quiet = UINT64_C(1) << 62, one = UINT64_C(1) << 63;
    if (nan_a || nan_b) {
        if (kind == '-') bx ^= 0x8000;
        if ((nan_a && !(a & quiet)) || (nan_b && !(b & quiet))) raised = 1;
        bool first = nan_a && (!nan_b || a > b || (a == b && !(ax >> 15)));
        result = (first ? a : b) | quiet;
        exponent = first ? ax : bx;
        sign = 0;
    } else {
        bool invalid, infinite;
        if (kind == '*') { invalid = (inf_a && !b) || (inf_b && !a); infinite = inf_a || inf_b; }
        else if (kind == '/') {
            invalid = (inf_a && inf_b) || (!a && !b);
            infinite = inf_a || !b;
            if (!invalid && !inf_a && !b) raised = 4;
        } else {
            invalid = inf_a && inf_b && sign;
            infinite = inf_a || inf_b;
            sign = (inf_b || (!inf_a && eb > ea) ? bx : ax) & 0x8000;
        }
        if (invalid) { result = one | quiet; exponent = 0xffff; sign = 0; raised = 1; }
        else if (infinite) { result = one; exponent = 32767; }
        else if (kind != '/' || !inf_b) {
            // Finite, and too large or too small: an infinity or a zero.
            int e = kind == '*' ? ea + eb - 16383 : kind == '/' ? ea - eb + 16383 : ea > eb ? ea : eb;
            if (e > 16383) { result = one; exponent = 32767; raised = 0x28; }
            else raised = 0x30;
        }
    }
    if (raised & ~s->fcw & 63) return false;
    s->fsw |= raised;
    exponent |= sign;
    memcpy(x, &result, 8);
    memcpy(x + 8, &exponent, 2);
    return true;
}

// Round a value to the precision and direction of the control word.
static void extended_round(X86System *s, uint8_t *x)
{
    unsigned bits = (s->fcw & 0x300) == 0 ? 24 : (s->fcw & 0x300) == 0x200 ? 53 : 64, mode = (s->fcw >> 10) & 3;
    uint64_t v;
    uint16_t e;
    memcpy(&v, x, 8);
    memcpy(&e, x + 8, 2);
    if (bits == 64 || !v || (e & 32767) == 32767) return;
    uint64_t unit = UINT64_C(1) << (64 - bits), rest = v & (unit - 1);
    if (!rest) return;
    v -= rest;
    bool up = mode == 0 ? rest > unit / 2 || (rest == unit / 2 && (v & unit)) : mode == 1 ? e >> 15 : mode == 2 ? !(e >> 15) : false;
    if (up && !(v += unit)) { v = UINT64_C(1) << 63; e++; }
    memcpy(x, &v, 8);
    memcpy(x + 8, &e, 2);
}

// x = x kind y. Programs from other systems run with the precision of a
// double; when both values are doubles the host rounds the result once, as
// the processor does.
static bool x87_arith(X86System *s, uint8_t *x, const uint8_t *y, char kind)
{
    uint64_t p, q;
    if ((s->fcw & 0x300) == 0x200 && extended_to_double(&p, x) && extended_to_double(&q, y)) {
        uint8_t back[10];
        volatile double a, b, v;
        extended_from_double(back, p);
        bool exact = !memcmp(back, x, 10);
        extended_from_double(back, q);
        exact = exact && !memcmp(back, y, 10);
        memcpy((void *)&a, &p, 8);
        memcpy((void *)&b, &q, 8);
        if (exact && isfinite(a) && isfinite(b)) {
            static const int modes[] = { FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO };
            int before = fegetround();
            fesetround(modes[(s->fcw >> 10) & 3]);
            v = kind == '+' ? a + b : kind == '-' ? a - b : kind == '*' ? a * b : a / b;
            fesetround(before);
            if (isnormal(v) || (v == 0 && (kind == '+' || kind == '-' || (kind == '*' ? a == 0 || b == 0 : a == 0)))) {
                memcpy(&p, (void *)&v, 8);
                extended_from_double(x, p);
                return true;
            }
        }
    }
    if (kind == '*' || kind == '/' ? extended_product(x, y, kind == '/') : extended_sum(x, y, kind == '-')) {
        if ((s->fcw & 0x300) != 0x300) extended_round(s, x);
        return true;
    }
    return extended_special(s, x, y, kind);
}

// FIST, FISTP and FISTTP share the same extended-precision conversion.
// Check range and the invalid-operation mask before changing memory.
static PT_NO_SIMD bool integer_result(X86System *s, unsigned top, unsigned n, unsigned mode, uint64_t *out)
{
    uint64_t sig,v=0,limit=UINT64_C(1)<<(8*n-1);
    uint16_t ex;
    memcpy(&sig,s->st[top],8);
    memcpy(&ex,s->st[top]+8,2);
    int e=(ex&32767)-16383;
    if (e>63) v=UINT64_MAX;
    else if (e==63) v=sig;
    else {
        unsigned shift=e < -1 ? 65 : 63-e;
        if (shift<64) v=sig>>shift;
        uint64_t rest=shift>=64 ? sig : sig&((UINT64_C(1)<<shift)-1);
        uint64_t half=shift>64 ? 0 : UINT64_C(1)<<(shift-1);
        if ((!mode && half && (rest>half || (rest==half && (v&1)))) ||
            (rest && mode==((ex&32768) ? 1u : 2u))) ++v;
    }
    if (v>limit || (v==limit && !(ex&32768))) {
        if (!(s->fcw&1)) return false;
        s->fsw |= 1;
        v=limit;
    } else if (ex&32768) v=0-v;
    *out=v;
    return true;
}

// Fast FLD, FILD, FST and FSTP on already validated RAM. The translator
// supplies the transfer width and direction. Reject before committing any
// stack or RAM changes if a precise x87 exception path is required.
PT_NO_SIMD void x86_x87_sync_readonly(X86System *s)
{
    uint8_t mask=s->st_fp64_mask;
    if (!mask) return;
    for (unsigned i=0;i<8;i++) {
        if (mask&(1u<<i)) {
            uint64_t bits;
            memcpy(&bits,&s->st_fp64[i],8);
            extended_from_double(s->st[i],bits);
        }
    }
}

PT_NO_SIMD void x86_x87_sync_all(X86System *s)
{
    if (!s->st_fp64_mask) return;
    x86_x87_sync_readonly(s);
    s->st_fp64_mask=0;
}

PT_NO_SIMD bool x86_stack_transfer(X86System *s, uint8_t *ram, unsigned width, unsigned action)
{
    x86_x87_sync(s);
    if (!s->fpu_initialized || (s->cr0&12)) return false;
    unsigned top=(s->fsw>>11)&7;
    if (action==X87_LOAD || action==X87_INTEGER) {
        top=(top+7)&7;
        if (s->ftw&(1u<<top)) return false;
        if (width==10) memcpy(s->st[top],ram,10);
        else if (action==X87_INTEGER && width==8) {
            int64_t i;
            memcpy(&i,ram,8);
            extended_from_int64(s->st[top],i);
        } else if (width==8) {
            uint64_t bits;
            memcpy(&bits,ram,8);
            extended_from_double(s->st[top],bits);
        } else if (action==X87_INTEGER) {
            int32_t i;
            memcpy(&i,ram,4);
            extended_from_int32(s->st[top],i);
        } else {
            uint32_t f;
            memcpy(&f,ram,4);
            extended_from_single(s->st[top],f);
        }
        s->ftw|=1u<<top;
    } else {
        if (!(s->ftw&(1u<<top))) return false;
        if (action>=X87_FIST) {
            uint64_t v;
            unsigned mode=action==X87_FISTTP ? 3 : (s->fcw>>10)&3;
            if (!integer_result(s,top,width,mode,&v)) return false;
            if (width==2) { uint16_t u=(uint16_t)v; memcpy(ram,&u,2); }
            else if (width==4) { uint32_t u=(uint32_t)v; memcpy(ram,&u,4); }
            else memcpy(ram,&v,8);
            if (action==X87_FIST) return true;
        } else if (width==10) memcpy(ram,s->st[top],10);
        else if (width==8) {
            uint64_t bits;
            if ((s->fcw&0xc00) || !extended_to_double(&bits,s->st[top])) return false;
            memcpy(ram,&bits,8);
        } else {
            uint32_t bits;
            uint16_t exceptions;
            if (!extended_single(s->st[top],(s->fcw>>10)&3,&bits,&exceptions) ||
                (exceptions & ~s->fcw & 63)) return false;
            memcpy(ram,&bits,4);
            s->fsw=(s->fsw&~0x200)|exceptions;
        }
        if (action==X87_STORE) return true;
        s->ftw&=~(1u<<top);
        top=(top+1)&7;
    }
    s->fsw=(s->fsw&~0x3800)|(top<<11);
    return true;
}

// Fast FADD, FMUL, FSUB, FSUBR on register or already validated float32/float64 RAM.
// Pure integer PT_NO_SIMD: leaves CPU state untouched on any exception/fallback.
PT_NO_SIMD bool x86_stack_arith(X86System *s, const uint8_t *ram, unsigned encoding)
{
    x86_x87_sync(s);
    if (!s->fpu_initialized || (s->cr0&12) || (s->fcw&0xf00)!=0x300) return false;
    unsigned op=encoding>>8, m=encoding&255;
    unsigned top=(s->fsw>>11)&7, field=(m>>3)&7;
    if (field>5) return false; // no FDIV here: the exact step does it
    if (!(s->ftw&(1u<<top))) return false;
    bool mem=ram!=NULL;
    unsigned idx=(top+(m&7))&7;
    bool dest_i=!mem && op!=0xd8;
    uint8_t *dst=s->st[dest_i ? idx : top], other[10];
    if (!mem) {
        if (!(s->ftw&(1u<<idx))) return false;
        memcpy(other,s->st[dest_i ? top : idx],10);
    } else if (op==0xdc) {
        uint64_t bits;
        memcpy(&bits,ram,8);
        extended_from_double(other,bits);
    } else {
        uint32_t bits;
        memcpy(&bits,ram,4);
        extended_from_single(other,bits);
    }
    bool reverse=field>=4 && ((field&1)^dest_i);
    uint8_t *x=reverse ? other : dst, *y=reverse ? dst : other;
    if (field==1) {
        if (!extended_mul(x,y)) return false;
    } else if (!extended_sum(x,y,field!=0)) return false;
    if (reverse) memcpy(dst,other,10);
    if (op==0xde) {
        s->ftw &= ~(1u<<top);
        s->fsw=(s->fsw&~0x3800)|(((top+1)&7)<<11);
    }
    return true;
}

// The tag word of an environment in memory, from the registers in use.
static uint16_t x87_tags(const X86System *s)
{
    unsigned tags = 0;
    for (unsigned i = 0; i < 8; i++) {
        uint64_t m;
        uint16_t e;
        memcpy(&m, s->st[i], 8);
        memcpy(&e, s->st[i] + 8, 2);
        e &= 32767;
        unsigned tag = !(s->ftw & (1u << i)) ? 3 : !e && !m ? 1 : !e || e == 32767 || !(m >> 63) ? 2 : 0;
        tags |= tag << (2 * i);
    }
    return (uint16_t)tags;
}

static uint8_t x87_in_use(uint16_t tags)
{
    unsigned used = 0;
    for (unsigned i = 0; i < 8; i++) if (((tags >> (2 * i)) & 3) != 3) used |= 1u << i;
    return (uint8_t)used;
}

static void x87_top(X86System *s, unsigned top)
{
    s->fsw = (uint16_t)((s->fsw & ~0x3800) | ((top & 7) << 11));
}

// C3, C2 and C0 of a comparison. A quiet NaN is an invalid operand for the
// ordered ones only.
static bool x87_compare(X86System *s, const uint8_t *p, const uint8_t *q, bool ordered)
{
    uint64_t x, y;
    uint16_t a, b;
    memcpy(&x, p, 8); memcpy(&a, p + 8, 2);
    memcpy(&y, q, 8); memcpy(&b, q + 8, 2);
    bool nan_a = (a & 32767) == 32767 && x << 1, nan_b = (b & 32767) == 32767 && y << 1;
    unsigned code = 0;
    if (nan_a || nan_b) {
        bool signalling = (nan_a && !(x & (UINT64_C(1) << 62))) || (nan_b && !(y & (UINT64_C(1) << 62)));
        if (ordered || signalling) {
            if (!(s->fcw & 1)) return false;
            s->fsw |= 1;
        }
        code = 0x4500;
    } else if ((a == b && x == y) || (!x && !y)) code = 0x4000;
    else if ((a ^ b) & 32768 ? a >> 15 : (a < b || (a == b && x < y)) ^ (a >> 15)) code = 0x100;
    s->fsw = (uint16_t)((s->fsw & ~0x4700) | code);
    return true;
}

// The x87 instructions Mac compilers do not emit: comparisons that leave
// their result in the status word, stack bookkeeping, FSINCOS, FPTAN and
// FXTRACT, and the whole state in memory.
static bool x87_uncommon_opcode(unsigned op, unsigned m)
{
    bool mem = m < 0xc0;
    unsigned field = (m >> 3) & 7;
    switch (op) {
    case 0xd8: case 0xdc: return field == 2 || field == 3;
    case 0xd9: return m == 0xd0 || m == 0xe4 || m == 0xe5 || m == 0xf2 || m == 0xf4 || m == 0xf6 || m == 0xf7 || m == 0xfb ||
                      (mem && (field == 4 || field == 6));
    case 0xda: return m == 0xe9 || (mem && (field == 2 || field == 3));
    case 0xdb: return m == 0xe2;
    case 0xdd: return mem ? field == 4 || field >= 6 : field == 0 || field == 2 || field == 4 || field == 5;
    case 0xde: return m == 0xd9 || (mem && (field == 2 || field == 3));
    }
    return false;
}

static X86Step x87_uncommon(Decode *d, unsigned op, unsigned m, uint64_t va)
{
    X86System *s = d->cpu;
    if (!s->fpu_initialized || (s->cr0 & 4)) STOP;
    x86_x87_sync(s);
    bool mem = m < 0xc0;
    unsigned field = (m >> 3) & 7, top = (s->fsw >> 11) & 7, index = (top + (m & 7)) & 7, next = (top + 1) & 7;
    bool used = s->ftw & (1u << top);
    uint8_t other[10] = {0};
    uint64_t v;
    if ((mem && (op == 0xd9 || (op == 0xdd && field != 7)))) {
        // FNSTENV, FLDENV, FNSAVE, FRSTOR in the 32-bit format.
        struct { uint16_t env[14]; uint8_t st[8][10]; } state;
        _Static_assert(sizeof state == 108, "x87 state");
        size_t bytes = op == 0xd9 ? sizeof state.env : sizeof state;
        if (field == 4) {
            TRY(vector_memory(d, va, &state, (unsigned)bytes, false));
            s->fcw = state.env[0];
            s->fsw = state.env[2];
            s->ftw = x87_in_use(state.env[4]);
            if (op == 0xdd) for (unsigned i = 0; i < 8; i++) memcpy(s->st[((s->fsw >> 11) + i) & 7], state.st[i], 10);
            return OK;
        }
        memset(&state, 0, sizeof state);
        state.env[0] = s->fcw; state.env[1] = 65535;
        state.env[2] = s->fsw; state.env[3] = 65535;
        state.env[4] = x87_tags(s); state.env[5] = 65535;
        for (unsigned i = 0; i < 8; i++) memcpy(state.st[i], s->st[(top + i) & 7], 10);
        TRY(vector_memory(d, va, &state, (unsigned)bytes, true));
        if (op == 0xd9) s->fcw |= 63;
        else { s->fcw = 0x37f; s->fsw = 0; s->ftw = 0; }
        return OK;
    }
    if (op == 0xdd && mem) { v = s->fsw; return data(d, va, 2, &v, true); } // FNSTSW
    if (op == 0xdb) { s->fsw &= 0x7f00; return OK; } // FNCLEX
    if (op == 0xd9 && m == 0xd0) return OK; // FNOP
    if (op == 0xd9 && (m == 0xf6 || m == 0xf7)) { // FDECSTP, FINCSTP
        s->fsw &= ~0x200;
        x87_top(s, m == 0xf6 ? top + 7 : next);
        return OK;
    }
    if (op == 0xdd && field == 0) { s->ftw &= ~(1u << index); return OK; } // FFREE
    if (op == 0xd9 && m == 0xe5) { // FXAM
        uint16_t e;
        memcpy(&v, s->st[top], 8);
        memcpy(&e, s->st[top] + 8, 2);
        unsigned x = e & 32767;
        unsigned code = !used ? 0x4100 : x == 32767 ? (v << 1 ? 0x100 : 0x500) : !x && !v ? 0x4000 : !x ? 0x4400 : 0x400;
        s->fsw = (uint16_t)((s->fsw & ~0x4700) | code | (e >> 15 ? 0x200 : 0));
        return OK;
    }
    if (!used) STOP;
    if (op == 0xdd && field == 2) { // FST ST(i)
        memmove(s->st[index], s->st[top], 10);
        s->ftw |= 1u << index;
        return OK;
    }
    if (op == 0xd9 && m != 0xe4) { // FPTAN, FXTRACT, FSINCOS: one in, two out
        unsigned pushed = (top + 7) & 7;
        if ((s->ftw & (1u << pushed)) || (s->fcw & 0x3f) != 0x3f || !extended_to_double(&v, s->st[top])) STOP;
        double x, first, second;
        memcpy(&x, &v, 8);
        s->fsw &= ~0x600;
        if (m == 0xf4) { // exponent and significand, exact in the 80-bit format
            uint16_t e;
            memcpy(&e, s->st[top] + 8, 2);
            memcpy(&v, s->st[top], 8);
            if (!v) { // log2(0)
                memcpy(s->st[pushed], s->st[top], 10);
                const uint64_t one = UINT64_C(1) << 63;
                const uint16_t minus = 0xffff;
                memcpy(s->st[top], &one, 8);
                memcpy(s->st[top] + 8, &minus, 2);
                s->fsw |= 4;
                s->ftw |= 1u << pushed;
                x87_top(s, pushed);
                return OK;
            }
            if (!(v >> 63) || (e & 32767) == 32767) STOP;
            memcpy(s->st[pushed], &v, 8);
            uint16_t unit = (uint16_t)(16383 | (e & 32768));
            memcpy(s->st[pushed] + 8, &unit, 2);
            extended_from_int32(s->st[top], (e & 32767) - 16383);
        } else {
            if (!isfinite(x)) STOP;
            if (fabs(x) >= 0x1p63) { s->fsw |= 0x400; return OK; }
            first = m == 0xf2 ? tan(x) : sin(x);
            second = m == 0xf2 ? 1.0 : cos(x);
            memcpy(&v, &first, 8);
            extended_from_double(s->st[top], v);
            memcpy(&v, &second, 8);
            extended_from_double(s->st[pushed], v);
        }
        s->ftw |= 1u << pushed;
        x87_top(s, pushed);
        return OK;
    }
    // Comparisons.
    bool ordered = !(op == 0xda && m == 0xe9) && !(op == 0xdd);
    unsigned pops = (op == 0xda && m == 0xe9) || (op == 0xde && m == 0xd9) ? 2 : (op == 0xd9 ? 0 : field == 3 || field == 5);
    if (!mem && op != 0xd9) {
        if (pops == 2) index = next;
        if (!(s->ftw & (1u << index))) STOP;
        memcpy(other, s->st[index], 10);
    } else if (mem) {
        unsigned n = op == 0xdc ? 8 : op == 0xde ? 2 : 4;
        TRY(data(d, va, n, &v, false));
        if (op == 0xd8) {
            float f;
            double x;
            uint32_t bits = (uint32_t)v;
            memcpy(&f, &bits, 4);
            x = f;
            memcpy(&v, &x, 8);
            extended_from_double(other, v);
        } else if (op == 0xdc) extended_from_double(other, v);
        else extended_from_int32(other, op == 0xde ? (int16_t)v : (int32_t)v);
    } // FTST compares with the zero already there
    if (!x87_compare(s, s->st[top], other, ordered)) STOP;
    for (unsigned i = 0; i < pops; i++) s->ftw &= ~(1u << ((top + i) & 7));
    x87_top(s, top + pops);
    return OK;
}

static X86Step x87_special(Decode *d,unsigned m,Operand rm,bool small,uint64_t va)
{
    X86System *s=d->cpu;
    unsigned field=(m>>3)&7;
    uint64_t a,b;
    if (s->cr0 & 8) return lazy_fpu(d);
    if (!small && s->fpu_initialized && x87_uncommon_opcode(0xd9,m)) return x87_uncommon(d,0xd9,m,va);
    if (m==0xf1 || m==0xf9 || m==0xf0 || m==0xfa || m>=0xfc || m==0xf3) {
        // Host transcendental functions use double precision on arm64.
        unsigned top=(s->fsw>>11)&7, next=(top+1)&7;
        bool pop=m==0xf1 || m==0xf9 || m==0xf3;
        if ((s->cr0&4) || !(s->ftw&(1u<<top)) || (s->fcw&0x3f)!=0x3f) STOP;
        if (!extended_to_double(&a,s->st[top])) STOP;
        double value;
        memcpy(&value,&a,8);
        bool was_nan=isnan(value);
        if (m==0xfc) {
            switch ((s->fcw>>10)&3) {
            case 0: value=nearbyint(value); break;
            case 1: value=floor(value); break;
            case 2: value=ceil(value); break;
            default: value=trunc(value); break;
            }
        } else if (m==0xfa) value=sqrt(value);
        else if (m>=0xfe) {
            if (fabs(value)>=0x1p63) { s->fsw|=0x400; return OK; }
            s->fsw&=~0x400;
            value=m==0xfe ? sin(value) : cos(value);
        }
        else if (m==0xf0) value=expm1(value*0x1.62e42fefa39efp-1);
        else {
            if (!(s->ftw&(1u<<next)) || !extended_to_double(&b,s->st[next])) STOP;
            double y;
            memcpy(&y,&b,8);
            if (m==0xfd) {
                if (isnan(y)) STOP;
                value=ldexp(value,y>32767 ? 32767 : y<-32768 ? -32768 : (int)y);
            } else if (m==0xf3) value=atan2(y,value);
            else value=y*(m==0xf1 ? log2(value) : log1p(value)*0x1.71547652b82fep0);
        }
        if (pop) {
            s->ftw &= ~(1u<<top);
            top=next;
            s->fsw=(s->fsw & ~0x3800)|(top<<11);
        }
        if (isnan(value) && !was_nan) { // an invalid operation answers with the negative NaN
            value=-fabs(value);
            s->fsw|=1;
        }
        memcpy(&a,&value,8);
        extended_from_double(s->st[top],a);
        if (s->fast_x87 && isfinite(value)) {
            s->st_fp64[top]=value;
            s->st_fp64_mask|=(uint8_t)(1u<<top);
        }
        return OK;
    }
    if (m==0xe0 || m==0xe1) {
        unsigned top=(s->fsw>>11)&7;
        if ((s->cr0&4) || !(s->ftw&(1u<<top))) STOP;
        if (m==0xe0) s->st[top][9]^=128;
        else s->st[top][9]&=127;
        return OK;
    }
    if (m>=0xe8 && m<=0xee) {
        unsigned top=((s->fsw>>11)+7)&7;
        if (s->ftw & (1u<<top)) STOP;
        static const uint64_t mantissa[]={
            0x8000000000000000ull,0xd49a784bcd1b8afeull,0xb8aa3b295c17f0bcull,
            0xc90fdaa22168c235ull,0x9a209a84fbcff799ull,0xb17217f7d1cf79acull,0};
        static const uint16_t exp[]={16383,16384,16383,16384,16381,16382,0};
        if ((s->cr0&4) || ((s->fcw&0xc00) && m!=0xe8 && m!=0xee)) STOP;
        memcpy(s->st[top],mantissa+(m-0xe8),8);
        memcpy(s->st[top]+8,exp+(m-0xe8),2);
        s->ftw |= 1u<<top;
        s->fsw=(s->fsw & ~0x3800)|(top<<11);
        return OK;
    }
    if (rm.memory && (field==2 || field==3)) { // FST / FSTP m32real
        unsigned top=(s->fsw>>11)&7;
        uint32_t bits;
        uint16_t exceptions;
        if ((s->cr0&4) || !(s->ftw&(1u<<top)) ||
            !extended_single(s->st[top],(s->fcw>>10)&3,&bits,&exceptions) ||
            (exceptions & ~s->fcw & 63)) STOP;
        a=bits;
        TRY(data(d,va,4,&a,true));
        s->fsw=(s->fsw & ~0x200) | exceptions;
        if (field==3) {
            s->ftw &= ~(1u<<top);
            s->fsw=(s->fsw & ~0x3800) | (((top+1)&7)<<11);
        }
        return OK;
    }
    if ((m&0xf0)==0xc0 || (rm.memory && !field)) {
        if (s->cr0 & 4) STOP;
        unsigned top=(s->fsw>>11)&7, index=(top+(m&7))&7;
        if (!rm.memory && !(s->ftw&(1u<<index))) STOP;
        if (!rm.memory && (m&8)) {
            if (!(s->ftw&(1u<<top))) STOP;
            uint8_t tmp[10];
            memcpy(tmp,s->st[top],10);
            memmove(s->st[top],s->st[index],10);
            memcpy(s->st[index],tmp,10);
            return OK;
        }
        top=(top+7)&7;
        if (s->ftw&(1u<<top)) STOP;
        if (rm.memory) {
            float f;
            TRY(vector_memory(d,va,&f,4,false));
            double v=f;
            memcpy(&a,&v,8);
            extended_from_double(s->st[top],a);
        } else memcpy(s->st[top],s->st[index],10);
        s->ftw |= 1u<<top;
        s->fsw = (s->fsw & ~0x3800) | (top<<11);
        return OK;
    }
    if ((m==0xf8 || m==0xf5) && !(s->cr0 & 12)) {
        // FPREM, and FPREM1, which rounds the quotient to nearest (even).
        // A partial reduction leaves C2 set until the quotient fits.
        unsigned top = (s->fsw>>11)&7, divisor = (top+1)&7;
        if (!(s->ftw & (1u<<top)) || !(s->ftw & (1u<<divisor))) STOP;
        uint8_t *x = s->st[top], *y = s->st[divisor];
        uint16_t ex,ey;
        memcpy(&a,x,8); memcpy(&b,y,8);
        memcpy(&ex,x+8,2); memcpy(&ey,y+8,2);
        int diff = (ex & 32767) - (ey & 32767);
        bool x_inf=(ex&32767)==32767 && a==UINT64_C(1)<<63, y_inf=(ey&32767)==32767 && b==UINT64_C(1)<<63;
        bool x_finite=(ex&32767)!=32767 && (!a || a>>63), y_zero=!(ey&32767) && !b;
        if ((y_zero && (x_finite || x_inf)) || (x_inf && (y_inf || b>>63))) {
            // A zero divisor or an infinite dividend is an invalid
            // operation: with the exception masked the result is the
            // default NaN. Photo Booth takes fmod(0,0) when it opens.
            if (!(s->fcw&1)) STOP;
            static const uint8_t indefinite[10]={0,0,0,0,0,0,0,0xc0,0xff,0xff};
            memcpy(x,indefinite,10);
            s->fsw=(s->fsw&~0x4700)|1;
            if (s->fast_x87) s->st_fp64_mask&=(uint8_t)~(1u<<top);
            return OK;
        }
        if (y_inf && x_finite) { // the dividend is its own remainder
            s->fsw &= ~0x4700;
            return OK;
        }
        if (!(b>>63) || (ey&32767)==32767 || (ex&32767)==32767) STOP;
        s->fsw &= ~0x4700;
        bool nearest = m==0xf5;
        if (!a || diff < (nearest ? -1 : 0)) return OK;
        if (diff<0) {
            // Between half the divisor and the divisor: the nearest
            // multiple is the divisor itself, and the remainder changes sign.
            if (a<=b) return OK; // at most half; a tie keeps the even quotient 0
            __uint128_t r = ((__uint128_t)b<<1) - a;
            // a > b and both have bit 63 set, so 0 < r < 2^64.
            uint64_t rem = (uint64_t)r;
            int exp = ex&32767;
            unsigned n = (unsigned)__builtin_clzll(rem);
            rem <<= n;
            exp -= (int)n;
            if (exp<=0) STOP;
            s->fsw |= 0x200; // quotient 1
            ex = (uint16_t)(((ex^32768)&32768) | exp);
            memcpy(x,&rem,8); memcpy(x+8,&ex,2);
            return OK;
        }
        unsigned shift = diff<64 ? diff : 32;
        __uint128_t value = (__uint128_t)a<<shift;
        uint64_t rem = value%b, q = value/b;
        bool flip = false;
        if (diff>=64) s->fsw |= 0x400;
        else {
            if (nearest && (rem > b-rem || (rem == b-rem && (q&1)))) {
                rem = b-rem;
                q++;
                flip = true;
            }
            s->fsw |= ((q&4)<<6) | ((q&2)<<13) | ((q&1)<<9);
        }
        int exp = 0;
        if (rem) {
            unsigned n = __builtin_clzll(rem);
            rem <<= n;
            exp = (ex&32767)-shift-n;
            if (exp<=0) STOP;
        }
        ex = (((flip && rem) ? ex^32768 : ex)&32768) | exp;
        memcpy(x,&rem,8); memcpy(x+8,&ex,2);
        return OK;
    }
    if (!s->fpu_initialized || !rm.memory || (s->cr0 & 12)) STOP;
    a = s->fcw;
    if (field == 7) return data(d, va, 2, &a, true);
    if (field != 5) STOP;
    TRY(data(d, va, 2, &a, false));
    s->fcw = a;
    return OK;
}

static X86Step x87_operand(Decode *d,unsigned op,unsigned m,Operand rm,uint64_t va)
{
    X86System *s=d->cpu;
    if ((op==0xda || op==0xdb) && m>=0xc0 && m<0xe0) {
        static const unsigned mask[]={CF,ZF,CF|ZF,PF};
        unsigned top=(s->fsw>>11)&7, src=(top+(m&7))&7;
        if (!(s->ftw&(1u<<top)) || !(s->ftw&(1u<<src))) STOP;
        if (!!(s->frame.rflags&mask[(m>>3)&3]) != (op==0xdb))
            memmove(s->st[top],s->st[src],10);
        return OK;
    }
    if (op == 0xdb && m == 0xe3) {
        s->fcw = 0x37f;
        s->fsw = s->ftw = 0;
        s->fpu_initialized = true;
        return OK;
    }
    if (!s->fpu_initialized) STOP;
    if (x87_uncommon_opcode(op,m)) return x87_uncommon(d,op,m,va);
    unsigned top = (s->fsw>>11)&7, field = (m>>3)&7;
    if (op == 0xdf && m == 0xe0) {
        uint64_t *ax = &s->frame.gpr[AX];
        *ax = (*ax & ~UINT64_C(65535)) | s->fsw;
        return OK;
    }
    if ((op==0xdb || op==0xdf) && ((m&0xf8)==0xe8 || (m&0xf8)==0xf0)) { // F[U]COMI[P]
        unsigned other = (top+(m&7))&7;
        if (!(s->ftw&(1u<<top)) || !(s->ftw&(1u<<other))) STOP;
        uint64_t x,y;
        uint16_t a,b;
        memcpy(&x,s->st[top],8); memcpy(&a,s->st[top]+8,2);
        memcpy(&y,s->st[other],8); memcpy(&b,s->st[other]+8,2);
        // Infinities order like any other value. A NaN makes the result
        // unordered: ZF, PF and CF all set. FCOMI flags any NaN as invalid,
        // FUCOMI only a signalling one; an unmasked invalid is not modelled.
        bool nan_a = (a&32767)==32767 && (x<<1), nan_b = (b&32767)==32767 && (y<<1);
        bool unordered = nan_a || nan_b;
        if (unordered) {
            bool signalling = (nan_a && !(x&(UINT64_C(1)<<62))) || (nan_b && !(y&(UINT64_C(1)<<62)));
            if ((m&0xf8)==0xf0 || signalling) {
                if (!(s->fcw&1)) STOP;
                s->fsw |= 1;
            }
        }
        bool equal = (a==b && x==y) || (!x && !y);
        bool less = (a^b)&32768 ? a>>15 : (a<b || (a==b && x<y)) ^ (a>>15);
        s->frame.rflags = (s->frame.rflags & ~UINT64_C(0x8d5)) |
                          (unordered ? (ZF|PF|CF) : equal ? ZF : less ? CF : 0);
        if (op==0xdf) {
            s->ftw &= ~(1u<<top);
            s->fsw = (s->fsw & ~0x3800) | (((top+1)&7)<<11);
        }
        return OK;
    }
    if (op == 0xdd && (m&0xf8)==0xd8 && (s->ftw & (1u<<top))) {
        unsigned target = (top+(m&7))&7;
        memmove(s->st[target],s->st[top],10);
        s->ftw = (s->ftw | (1u<<target)) & ~(1u<<top);
        s->fsw = (s->fsw & ~0x3800) | (((top+1)&7)<<11);
        return OK;
    }
    if ((op==0xda || op==0xde) && rm.memory &&
        (field==0 || field==1 || field>=4)) {
        if (!(s->ftw&(1u<<top))) STOP;
        uint64_t v;
        TRY(data(d,va,op==0xda ? 4 : 2,&v,false));
        double f=op==0xda ? (int32_t)v : (int16_t)v;
        memcpy(&v,&f,8);
        uint8_t other[10];
        extended_from_double(other,v);
        bool reverse=field==5 || field==7;
        uint8_t *x=reverse ? other : s->st[top], *y=reverse ? s->st[top] : other;
        if (field==1 || field>=6) {
            if (!x87_arith(s,x,y,field>=6 ? '/' : '*')) STOP;
        } else if (!x87_arith(s,x,y,field!=0 ? '-' : '+')) STOP;
        if (reverse) memcpy(s->st[top],other,10);
        return OK;
    }
    if ((op==0xd8 || op==0xdc || (op==0xde && !rm.memory)) &&
        (field==0 || field==4 || field==5 || (!rm.memory && op!=0xde && (field==1 || field>=6)))) {
        if (!(s->ftw&(1u<<top))) STOP;
        unsigned idx=(top+(m&7))&7;
        bool dest_i=!rm.memory && op!=0xd8;
        uint8_t *dst=s->st[dest_i ? idx : top], other[10];
        if (!rm.memory) {
            if (!(s->ftw&(1u<<idx))) STOP;
            memcpy(other,s->st[dest_i ? top : idx],10);
        } else {
            double v;
            if (op==0xdc) TRY(vector_memory(d,va,&v,8,false));
            else { float f; TRY(vector_memory(d,va,&f,4,false)); v=f; }
            uint64_t bits; memcpy(&bits,&v,8);
            extended_from_double(other,bits);
        }
        bool reverse=field>=4 && ((field&1)^dest_i);
        uint8_t *x=reverse ? other : dst, *y=reverse ? dst : other;
        if (field==1 || field>=6) {
            if (!x87_arith(s,x,y,field>=6 ? '/' : '*')) STOP;
        } else if (!x87_arith(s,x,y,field!=0 ? '-' : '+')) STOP;
        if (reverse) memcpy(dst,other,10);
        if (op==0xde) {
            s->ftw &= ~(1u<<top);
            s->fsw=(s->fsw&~0x3800)|(((top+1)&7)<<11);
        }
        return OK;
    }
    if ((op==0xde && !rm.memory && (field==1 || field==6 || field==7)) ||
        ((op==0xd8 || op==0xdc) && rm.memory && (field==1 || field==6 || field==7))) {
        if (!(s->ftw & (1u<<top))) STOP;
        if (rm.memory) {
            float f;
            double v;
            uint64_t bits;
            if (op==0xdc) TRY(vector_memory(d,va,&v,8,false));
            else {
                TRY(vector_memory(d,va,&f,4,false));
                v=f;
            }
            memcpy(&bits,&v,8);
            uint8_t other[10];
            extended_from_double(other,bits);
            if (field==7) {
                if (!x87_arith(s,other,s->st[top],'/')) STOP;
                memcpy(s->st[top],other,10);
            } else if (!x87_arith(s,s->st[top],other,field==6 ? '/' : '*')) STOP;
            return OK;
        }
        unsigned target = (top+(m&7))&7;
        if (!(s->ftw & (1u<<target))) STOP;
        if (field==6) {
            if (!x87_arith(s,s->st[top],s->st[target],'/')) STOP;
            memmove(s->st[target],s->st[top],10);
        } else if (!x87_arith(s,s->st[target],s->st[top],field==7 ? '/' : '*')) STOP;
        s->ftw &= ~(1u<<top);
        s->fsw = (s->fsw & ~0x3800) | (((top+1)&7)<<11);
        return OK;
    }
    if (!rm.memory) STOP;
    bool wide = op == 0xdb;
    if ((op==0xdb || op==0xdf) && (field==2 || field==3 || (op==0xdf && field==7))) {
        if (!(s->ftw&(1u<<top))) STOP;
        unsigned n=op==0xdb ? 4 : field==7 ? 8 : 2;
        uint64_t v;
        if (!integer_result(s,top,n,(s->fcw>>10)&3,&v)) STOP;
        TRY(data(d,va,n,&v,true));
        if (field==2) return OK;
        s->ftw &= ~(1u<<top);
        top=(top+1)&7;
    } else if ((op==0xdd || op==0xdb || op==0xdf) && field==1) {
        unsigned width=op==0xdd ? 8 : op==0xdb ? 4 : 2;
        uint64_t v;
        if (!(s->ftw & (1u<<top)) || !integer_result(s,top,width,3,&v)) STOP;
        TRY(data(d,va,width,&v,true));
        s->ftw &= ~(1u<<top);
        top=(top+1)&7;
    } else if ((op == 0xdf && (field==5 || !field)) || (wide && !field)) {
        top = (top+7)&7;
        if (s->ftw & (1u<<top)) STOP;
        unsigned n = wide ? 4 : field ? 8 : 2;
        uint64_t v;
        TRY(data(d,va,n,&v,false));
        int64_t signed_value = n==8 ? (int64_t)v : n==4 ? (int32_t)v : (int16_t)v;
        v = signed_value<0 ? 0-(uint64_t)signed_value : (uint64_t)signed_value;
        uint16_t ex = 0;
        if (v) {
            unsigned shift = __builtin_clzll(v);
            v <<= shift;
            ex = (16383+63-shift) | (signed_value<0 ? 32768 : 0);
        }
        memcpy(s->st[top],&v,8);
        memcpy(s->st[top]+8,&ex,2);
        s->ftw |= 1u<<top;
    } else if ((wide && field==5) || (op==0xdd && field==0)) {
        top = (top+7)&7;
        if (s->ftw & (1u<<top)) STOP;
        uint64_t value;
        if (wide) TRY(vector_memory(d,va,s->st[top],10,false));
        else {
            TRY(data(d,va,8,&value,false));
            extended_from_double(s->st[top],value);
        }
        s->ftw |= 1u<<top;
    } else if ((wide && field==7) || (op==0xdd && (field==3 || field==2))) {
        if (!(s->ftw & (1u<<top))) STOP;
        uint64_t value;
        if (wide) TRY(vector_memory(d,va,s->st[top],10,true));
        else {
            if ((s->fcw & 0xc00) || !extended_to_double(&value,s->st[top])) STOP;
            TRY(data(d,va,8,&value,true));
        }
        if (field==2) return OK;
        s->ftw &= ~(1u<<top);
        top = (top+1)&7;
    } else STOP;
    s->fsw = (s->fsw & ~0x3800) | (top<<11);
    return OK;
}

static X86Step x87(Decode *d, unsigned op)
{
    X86System *s = d->cpu;
    if (s->cr0 & 4) STOP;
    if (s->cr0 & 8) return lazy_fpu(d);
    uint64_t m;
    TRY(fetch(d,1,&m));
    Operand rm;
    TRY(modrm(d,m,&rm));
    return x87_operand(d,op,m,rm,address(d,rm)+(d->gs ? s->gs_base : 0));
}

// Operands are decoded at block construction. A failed operation must
// preserve the stack, including C2 when FPREM cannot finish.
bool x86_block_x87(X86System *s,X86Memory *mem,uint64_t va,unsigned encoding, X86Step *failure)
{
    if (encoding==0x9b) return x86_wait_vector(s)==0;
    if (s->cr0&12) return false;
    unsigned op=encoding>>8,m=encoding&255;
    unsigned field=(m>>3)&7;
    bool mem_op=m<192;
    bool cw_only=(op==0xd9 && mem_op && (field==5 || field==7));
    uint8_t saved_mask=s->st_fp64_mask;
    if (!cw_only) x86_x87_sync(s);
    Operand rm={.memory=mem_op};
    uint8_t saved_st[8][10];
    if (!cw_only) memcpy(saved_st,s->st,sizeof saved_st);
    uint16_t saved_fcw=s->fcw, saved_fsw=s->fsw;
    uint8_t saved_ftw=s->ftw;
    bool saved_init=s->fpu_initialized;
    uint64_t saved_ax=s->frame.gpr[AX], saved_flags=s->frame.rflags;
    Decode d={.mem=mem,.cpu=s,.scalar=true};
#ifdef __aarch64__
    uint64_t saved_fpsr;
    __asm__ volatile("mrs %0,fpsr" : "=r"(saved_fpsr));
#endif
    *failure=op==0xd9 ? x87_special(&d,m,rm,false,va) : x87_operand(&d,op,m,rm,va);
#ifdef __aarch64__
    __asm__ volatile("msr fpsr,%0" :: "r"(saved_fpsr));
#endif
    if (failure->status) {
        if (!cw_only) memcpy(s->st,saved_st,sizeof saved_st);
        s->fcw=saved_fcw;
        s->fsw=saved_fsw;
        s->ftw=saved_ftw;
        s->st_fp64_mask=cw_only ? saved_mask : 0;
        s->fpu_initialized=saved_init;
        s->frame.gpr[AX]=saved_ax;
        s->frame.rflags=saved_flags;
        return false;
    }
    if (!cw_only && s->fast_x87) {
        // Keep unchanged FP64 shadow slots hot across read-only / single-slot x87 ops.
        bool is_cmp=((op==0xd8 || op==0xdc || (op==0xdd && !mem_op)) && (field==2 || field==3)) ||
                    (op==0xde && m==0xd9) || (op==0xd9 && (m==0xe4 || m==0xe5));
        bool is_fild=(op==0xdf && mem_op && (!field || field==5));
        bool is_fiarith=((op==0xda || op==0xde) && mem_op && (field==0 || field==1 || field>=4));
        bool is_trans=(op==0xd9 && !mem_op && (m==0xf0 || m==0xf1 || m==0xf3 || m==0xf5 || m==0xf8 || m==0xf9 || m==0xfa || m>=0xfc));
        if (is_cmp) {
            s->st_fp64_mask=saved_mask & s->ftw;
        } else if (is_fild || is_fiarith || is_trans) {
            unsigned top=(s->fsw>>11)&7;
            uint64_t bits=0;
            uint8_t keep=saved_mask & s->ftw & (uint8_t)~(1u<<top);
            if ((is_fild || is_trans || (saved_mask&(1u<<top))) && extended_to_double(&bits,s->st[top])) {
                double dv;
                memcpy(&dv,&bits,8);
                if (isfinite(dv)) {
                    s->st_fp64[top]=dv;
                    keep|=(uint8_t)(1u<<top);
                }
            }
            s->st_fp64_mask=keep;
        }
    }
    return true;
}

static X86Step interrupt_return(Decode *d)
{
    X86System *s=d->cpu;

    uint64_t target, cs, saved, stack, ss;
    TRY(pop(d, &target));
    TRY(pop(d, &cs));
    TRY(pop(d, &saved));
    TRY(pop(d, &stack));
    TRY(pop(d, &ss));
    if (!canonical(stack) || !canonical(target) || (saved & 0x64100)) STOP;
    if ((cs & 3) == 3) {
        TRY(return_user(d, cs, ss));
        if (!s->code64 && (target >> 32 || stack >> 32)) STOP;
    } else {
        if (cs != s->segment[1]) STOP;
        if (ss && ss != s->segment[2]) {
            if (ss > 65535) STOP;
            TRY(segment(d,2,ss));
            s->shadow = false;
        }
        s->segment[2] = ss;
    }
    s->frame.rflags=(saved & 0x203ed5) | 2;
    s->frame.gpr[SP]=stack;
    return branch(d,target,false);
}

static X86Step fx_memory(Decode *d, uint64_t va, unsigned field)
{
    X86System *s=d->cpu;
    uint64_t a;
    // CLFLUSH checks read permission even with CR0.TS set. Guest RAM
    // and the video aperture are coherent with the single CPU.
    if (field==7) return data(d,va,1,&a,false);
    if (s->cr0 & 8) return lazy_fpu(d);
    if ((s->cr0 & 4) || !(s->cr4 & 512)) STOP;
    if (field == 2) {
        TRY(data(d,va,4,&a,false));
        if (a & ~UINT64_C(0xffff)) STOP;
        s->mxcsr = a;
        return OK;
    }
    if (field == 3) {
        a = s->mxcsr;
        return data(d,va,4,&a,true);
    }
    if (field <= 1 && !s->real_mode) {
        size_t xmm = s->code64 ? 256 : 128; // XMM8-15 exist in 64-bit code only
        uint8_t image[512] = {0};
        uint32_t mask = 0xffff;
        a=va;
        if (a & 15) STOP;
        if (field == 1) {
            TRY(vector_memory(d,a,image,sizeof(image),false));
            uint32_t csr;
            memcpy(&csr,image+24,4);
            if (csr & ~mask) STOP;
            memcpy(&s->fcw, image, 2);
            memcpy(&s->fsw, image+2, 2);
            s->mxcsr=csr;
            s->ftw = image[4];
            for (unsigned i=0;i<8;i++)
                memcpy(s->st[((s->fsw>>11)+i)&7],image+32+16*i,10);
            memcpy(s->xmm, image+160, xmm);
            s->fpu_initialized = true;
            return OK;
        }
        if (!s->fpu_initialized) STOP;
        memcpy(image, &s->fcw, 2);
        memcpy(image+2, &s->fsw, 2);
        image[4] = s->ftw;
        for (unsigned i=0;i<8;i++)
            memcpy(image+32+16*i,s->st[((s->fsw>>11)+i)&7],10);
        memcpy(image+24, &s->mxcsr, 4);
        memcpy(image+28, &mask, 4);
        memcpy(image+160, s->xmm, xmm);
        return vector_memory(d,a,image,160+(unsigned)xmm,true);
    }
    STOP;
}

// Terminal operations use the same descriptor and MMU rules as the
// reference CPU. Never perform speculative device reads during a retry.
bool x86_block_segment(X86System *s, X86Memory *mem, uint64_t source, unsigned which, bool memory)
{
    if (which==1 || which>5) return false;
    Decode d={.mem=mem,.cpu=s,.scalar=true};
    if (memory && data(&d,source,2,&source,false).status) return false;
    return !segment(&d,which,(uint16_t)source).status;
}

bool x86_block_iret(X86System *s, X86Memory *mem)
{
    if (!s->code64 || user_mode(s)) return false;
    // A fault on the final stack slot or a failed descriptor check must
    // leave the original RSP, segments, mode and flags restartable.
    X86System next=*s;
    Decode d={.mem=mem,.cpu=&next,.scalar=true};
    if (interrupt_return(&d).status) return false;
    next.frame.rip=d.pc;
    *s=next;
    return true;
}

bool x86_block_fx(X86System *s, X86Memory *mem, uint64_t va, unsigned field, X86Step *failure)
{
    if (field!=7 && (s->cr0&12 || !(s->cr4&512))) return false;
    if (field==0) x86_x87_sync_readonly(s);
    else if (field==1) s->st_fp64_mask=0;
    Decode d={.mem=mem,.cpu=s,.scalar=true};
    *failure=fx_memory(&d,va,field);
    return !failure->status;
}

#ifdef PT_SNOW_BRIDGE
#include "snow-bridge.h"
#endif
#ifdef PT_SNOW_BRIDGE
typedef struct { X86System *cpu; X86Memory *mem; } SBMemory;
static bool sharing_move(void *opaque,uint64_t va,uint8_t *data,unsigned n,bool output)
{
    SBMemory *m=opaque;
    if (!va || va>=(1ull<<47) || n>(1ull<<47)-va) return false;
    uint64_t pages[SB_CHUNK/4096+1];
    unsigned count=0;
    for (unsigned i=0;i<n;) {
        unsigned len=4096-((va+i)&4095);
        if (len>n-i) len=n-i;
        X86Walk w=x86_walk(m->mem,va+i,output ? X86_WRITE : X86_READ,true);
        if (w.status!=X86_MAPPED || !x86_dma_range(m->mem->size,w.physical,len)) return false;
        pages[count++]=w.physical;
        i+=len;
    }
    for (unsigned j=0;j<count;j++) {
        unsigned len=4096-(pages[j]&4095);
        if (len>n) len=n;
        uint8_t *ptr=m->mem->ram+pages[j];
        if (output) {
            memcpy(ptr,data,len);
            snoop(m->cpu,pages[j],len);
        } else memcpy(data,ptr,len);
        n-=len;
        data+=len;
    }
    return !n;
}
#endif
#ifdef PT_SNOW_VIDEO
#include "snow-video.h"
#endif
void x86_block_cpuid(X86System *s,X86Memory *mem)
{
    uint64_t *g=s->frame.gpr;
#ifdef PT_SNOW_VIDEO
    if ((uint32_t)g[AX]==SNOW_VIDEO_LEAF && user_mode(s)) {
        uint32_t r[3]={0};
        g[AX]=snow_video_call(s,mem,g[CX],g[DX],r);
        g[BX]=r[0]; g[CX]=r[1]; g[DX]=r[2];
        return;
    }
#else
    (void)mem;
#endif
#ifdef PT_NATIVE_PROBE
    if (s->bus && user_mode(s) && g[AX]==0x50544750 && g[CX]>=1 && g[CX]<=8)
        s->bus->gpu_stage |= 1u << g[CX];
    if (s->bus && user_mode(s) && (uint32_t)g[AX]==0x50544751) {
        uint32_t index=(uint32_t)g[CX], word=(uint32_t)g[DX];
        if (index<64) s->bus->gfx[index]=(word&0x7fffffff)|0x80000000;
        else if (index==0xffff) s->bus->gfx_summary=(word&0xffffff)|0x80000000;
        else if ((index&0xffc0e000)==0x40000000 && s->bus->gfx_pictures)
            s->bus->gfx_pictures[(index>>16&63)*8192+(index&0x1fff)]=word;
    }
#endif
#ifdef PT_SNOW_BRIDGE
    if ((uint32_t)g[AX]-SB_MAGIC<=SB_BULK_WRITE && user_mode(s)) {
        SBRegs in={g[AX],g[BX],g[CX],g[DX]};
#ifdef PT_NATIVE_PROBE
        if (in.a==SB_MAGIC+SB_CAPS && in.b && in.b!=SB_HELPER_TAG)
            printf("Guest display mode %ux%u usable=%u\n",in.b,in.c,in.d);
#endif
        SBMemory context={s,mem};
        SBRegs r=in.a>=SB_MAGIC+SB_BULK_READ ? sb_bulk(in,sharing_move,&context) : sb_call(in);
        g[AX]=r.a; g[BX]=r.b; g[CX]=r.c; g[DX]=r.d;
        return;
    }
#endif
    cpuid(s, g);
}

static X86Step port_transfer(Decode *d,uint64_t a,unsigned bytes,bool out)
{
    X86System *s=d->cpu;
    X86SMP *p=s->smp;
    uint64_t b = s->frame.gpr[AX] & width_mask(bytes);
    if (p) os_unfair_lock_lock(&p->platform_lock);
    uint8_t *pic_mask = p ? p->pic_mask : s->pic_mask;
    uint32_t *pci_address = p ? &p->pci_address : &s->pci_address;
    uint16_t *pm_enable = p ? &p->pm_enable : &s->pm_enable;
    uint16_t *pm_control = p ? &p->pm_control : &s->pm_control;
    uint64_t now = sys_now_ticks(s);
    bool bad = false, reset = false;
    if ((a == 0x21 || a == 0xa1) && bytes == 1) {
        if (out) pic_mask[a >> 7] = b;
        else b = pic_mask[a >> 7];
    } else if (a >= 0x70 && a <= 0x73 && bytes == 1 && s->bus) {
        if (!rtc_port(&s->bus->rtc, a, now, out, &b)) bad = true;
    } else if (a>=0x300 && a<0x320 && bytes==1 && s->smc && s->smc->local) {
        smc_port(s->smc,a,out,&b);
    } else if (a == 0xcf8 && bytes == 4) {
        if (out) *pci_address = b & 0x80fffffc;
        else b = *pci_address;
    } else if (a >= 0xcfc && a + bytes <= 0xd00 && !(a & (bytes-1))) {
        if (s->bus && (*pci_address & 0x80000000)) {
            if (!s->bus->config(s->bus, (*pci_address & 0xfffffc) + a - 0xcfc,
                                bytes, &b, out)) bad = true;
        } else if (!out) b = width_mask(bytes);
    } else if (a == 0x400 && bytes == 2) {
        // No external wake sources. WAK_STS (bit 15) is set by a sleep
        // request the machine stayed awake through: XNU waits for it after
        // SLP_EN, and clears it by writing it back.
        if (out) { if (b & 0x8000) x86_sleep_woke = false; }
        else b = x86_sleep_woke ? 0x8000 : 0;
    } else if (a == 0x402 && bytes == 2) {
        if (out) *pm_enable = b;
        else b = *pm_enable;
    } else if (a == 0x404 && bytes == 2) {
        if (out && (b & 0x2000) && (b & 0x1c00)!=0x1400) {
            // Only S5 is advertised, and XNU still sleeps when Energy
            // Saver's timer runs out, as a new installation's does after ten
            // idle minutes. Its ACPI driver then waits for the power to go.
            // The machine's owner resumes the CPU the way firmware does
            // after suspend to RAM, at once: see xnu_resume.
            x86_sleep_requests++;
            x86_sleep_woke = true;
            s->sleep_request = true;
        } else if (out) {
            *pm_control = b;
            s->pm_control = b;
            if (p && (b & 0x3c00)==0x3400)
                __atomic_store_n(&p->power_off,1u,__ATOMIC_RELEASE);
        } else b = *pm_control | 1; // SCI enabled
    } else if (a == 0xcf9 && bytes == 1) {
        // Reset control register: a write with bits 1 and 2 resets the platform.
        if (!out) b = 0;
        else if ((b & 6) == 6) reset = true;
    } else if ((a == 0x60 || a == 0x64) && bytes == 1) {
        // No keyboard controller, only its reset line: status reads as idle
        // and command 0xfe pulses reset. Nothing reads these before a restart.
        if (!out) b = 0;
        else if (a == 0x64 && b == 0xfe) reset = true;
    } else if (a == 0x408 && bytes == 4 && !out) {
        // ACPI 24-bit timer, 3.579545 MHz from the virtual 2 GHz TSC.
        b = ((__uint128_t)now * 3579545 / 2000000000) & 0xffffff;
    } else bad = true;
    if (reset) {
        s->reset_request = true;
        if (p) __atomic_store_n(&p->reset,1u,__ATOMIC_RELEASE);
    }
    if (p) os_unfair_lock_unlock(&p->platform_lock);
    // Only S5 is advertised. Keep a rejected sleep request distinct from
    // an unknown instruction and preserve the exact port and control word.
    if (bad && a == 0x404 && out && bytes == 2)
        return (X86Step){STEP_SLEEP_UNSUPPORTED, a, (unsigned)b};
    if (bad) STOP;
    if (out) return OK;
    return access_op(d, (Operand){0}, bytes, &b, true);
}

bool x86_block_port(X86System *s,X86Memory *mem,unsigned spec)
{
    if (user_mode(s)) return false;
    Decode d={.cpu=s,.mem=mem};
    unsigned port=spec&16 ? spec>>8 : (uint16_t)s->frame.gpr[DX];
    return !port_transfer(&d,port,spec&7,spec&8).status;
}

static X86Step push_sized(Decode *d, uint64_t v, unsigned n)
{
    uint64_t *sp = &d->cpu->frame.gpr[SP], next = narrow(d, *sp - n);
    TRY(data(d, next, n, &v, true));
    *sp = next;
    return OK;
}

static X86Step pop_sized(Decode *d, uint64_t *v, unsigned n)
{
    uint64_t *sp = &d->cpu->frame.gpr[SP];
    TRY(data(d, narrow(d, *sp), n, v, false));
    *sp = narrow(d, *sp + n);
    return OK;
}

// One-byte instructions compilers rarely emit but old and hand-written code
// uses. A store or load that faults leaves every register unchanged: the
// caller restarts from its own copy of the CPU.
static bool uncommon_opcode(const X86System *s, unsigned op)
{
    if (s->real_mode) return false;
    switch (op) {
    case 0x9e: case 0x9f: case 0xf5: case 0xf8: case 0xf9: case 0xac: case 0xad:
    case 0xd7: case 0xc8: case 0xe0: case 0xe1: case 0xe2: case 0xe3:
        return true;
    case 0x60: case 0x61: case 0x06: case 0x0e: case 0x16: case 0x1e: case 0x07: case 0x17: case 0x1f:
    case 0x27: case 0x2f: case 0x37: case 0x3f: case 0xd4: case 0xd5:
        return !s->code64;
    }
    return false;
}

static X86Step uncommon(Decode *d, unsigned op, unsigned size, bool repeat)
{
    X86System *s = d->cpu;
    uint64_t *g = s->frame.gpr, *flags = &s->frame.rflags, a, b;
    switch (op) {
    case 0xf5: *flags ^= CF; return OK;                // CMC
    case 0xf8: *flags &= ~(uint64_t)CF; return OK;     // CLC
    case 0xf9: *flags |= CF; return OK;                // STC
    case 0x9e: *flags = (*flags & ~UINT64_C(0xd5)) | ((g[AX] >> 8) & 0xd5) | 2; return OK; // SAHF
    case 0x9f: g[AX] = (g[AX] & ~UINT64_C(0xff00)) | ((*flags & 0xd5) | 2) << 8; return OK; // LAHF
    case 0xac: case 0xad: // LODS
        if (d->addr32) STOP;
        if (repeat && !narrow(d, g[CX])) return OK;
        if (op == 0xac) size = 1;
        TRY(data(d, narrow(d, g[SI]) + (d->gs ? s->gs_base : 0), size, &a, false));
        TRY(access_op(d, (Operand){0}, size, &a, true));
        g[SI] = narrow(d, *flags & DF ? g[SI] - size : g[SI] + size);
        if (repeat && (g[CX] = narrow(d, g[CX] - 1))) d->pc = s->frame.rip;
        return OK;
    case 0xd7: // XLATB
        if (d->addr32) STOP;
        TRY(data(d, narrow(d, g[BX] + (uint8_t)g[AX]) + (d->gs ? s->gs_base : 0), 1, &a, false));
        g[AX] = (g[AX] & ~UINT64_C(255)) | a;
        return OK;
    case 0xc8: { // ENTER
        uint64_t locals, level;
        TRY(fetch(d, 2, &locals));
        TRY(fetch(d, 1, &level));
        if (size == 2) STOP;
        level &= 31;
        unsigned n = s->code64 ? 8 : 4;
        TRY(push_sized(d, g[BP], n));
        uint64_t frame = g[SP], base = g[BP];
        for (unsigned i = 1; i < level; i++) {
            base = narrow(d, base - n);
            TRY(data(d, base, n, &a, false));
            TRY(push_sized(d, a, n));
        }
        if (level) TRY(push_sized(d, frame, n));
        g[BP] = frame;
        g[SP] = narrow(d, g[SP] - locals);
        return OK;
    }
    case 0xe0: case 0xe1: case 0xe2: case 0xe3: { // LOOPNE, LOOPE, LOOP, JCXZ
        if (size == 2) STOP;
        TRY(fetch(d, 1, &a));
        bool wide = s->code64 && !d->addr32;
        uint64_t count = wide ? g[CX] : (uint32_t)g[CX];
        bool take;
        if (op == 0xe3) take = !count;
        else {
            count = wide ? count - 1 : (uint32_t)(count - 1);
            g[CX] = count;
            take = count && (op == 0xe2 || !!(*flags & ZF) == (op == 0xe1));
        }
        return take ? branch(d, d->pc + (int8_t)a, false) : OK;
    }
    case 0x60: { // PUSHA
        uint64_t old = g[SP];
        for (unsigned i = 0; i < 8; i++) TRY(push_sized(d, i == SP ? old : g[i], size));
        return OK;
    }
    case 0x61: // POPA leaves the stack pointer to its own arithmetic
        for (unsigned i = 8; i-- > 0;) {
            TRY(pop_sized(d, &a, size));
            if (i != SP) TRY(access_op(d, (Operand){ .reg = i }, size == 2 ? 2 : 4, &a, true));
        }
        return OK;
    case 0x06: case 0x0e: case 0x16: case 0x1e: return push_sized(d, s->segment[op >> 3], size);
    case 0x07: case 0x17: case 0x1f:
        TRY(pop_sized(d, &a, size));
        return segment(d, op >> 3, (uint16_t)a);
    case 0x27: case 0x2f: { // DAA, DAS
        uint8_t al = (uint8_t)g[AX], old = al;
        bool cf = *flags & CF, sub = op == 0x2f, low = (al & 15) > 9 || (*flags & AF), high = old > 0x99 || cf;
        if (low) { cf = cf || (sub ? al < 6 : al > 0xf9); al = sub ? al - 6 : al + 6; }
        if (high) { al = sub ? al - 0x60 : al + 0x60; cf = true; }
        *flags = arithmetic_flags(*flags, al, 0, al, 1, false);
        *flags = (*flags & ~(uint64_t)(CF | AF)) | (cf ? CF : 0) | (low ? AF : 0);
        g[AX] = (g[AX] & ~UINT64_C(255)) | al;
        return OK;
    }
    case 0x37: case 0x3f: { // AAA, AAS
        bool adjust = (g[AX] & 15) > 9 || (*flags & AF);
        uint16_t ax = (uint16_t)g[AX];
        if (adjust) ax = op == 0x37 ? ax + 0x106 : ax - 0x106;
        *flags = (*flags & ~(uint64_t)(CF | AF)) | (adjust ? CF | AF : 0);
        g[AX] = (g[AX] & ~UINT64_C(65535)) | (ax & 0xff0f);
        return OK;
    }
    default: { // AAM, AAD
        TRY(fetch(d, 1, &b));
        uint8_t al = (uint8_t)g[AX], ah = (uint8_t)(g[AX] >> 8);
        if (op == 0xd4) {
            if (!b) DIVIDE_ERROR;
            ah = al / (uint8_t)b;
            al = al % (uint8_t)b;
        } else { al = (uint8_t)(al + ah * b); ah = 0; }
        *flags = arithmetic_flags(*flags, al, 0, al, 1, false);
        g[AX] = (g[AX] & ~UINT64_C(65535)) | (uint64_t)ah << 8 | al;
        return OK;
    }
    }
}

// NOT and NEG with a LOCK prefix.
static X86Step locked_unary(Decode *d, Operand rm, unsigned size, bool negate)
{
    X86System *s = d->cpu;
    uint64_t a, value, mask = width_mask(size);
    if (!s->smp) {
        TRY(access_op(d, rm, size, &a, false));
        value = (negate ? 0 - a : ~a) & mask;
        TRY(access_op(d, rm, size, &value, true));
    } else {
        X86Operand m;
        TRY(smp_resolve_ram_write(d, address(d, rm) + (d->gs ? s->gs_base : 0), size, &m));
        if (m.first_bytes == size && !(m.physical[0] & (size - 1))) {
            uint8_t *ram = d->mem->ram + m.physical[0];
            a = smp_load_size(ram, size);
            do value = (negate ? 0 - a : ~a) & mask; while (!smp_cas_size(ram, size, &a, value));
            snoop(s, m.physical[0], size);
            x86_smp_notify_write_pfn(s->smp, s->apic_id, m.physical[0] >> 12);
        } else {
            os_unfair_lock_lock(&s->smp->platform_lock);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            X86Step r = access_op(d, rm, size, &a, false);
            if (!r.status) {
                value = (negate ? 0 - a : ~a) & mask;
                r = access_op(d, rm, size, &value, true);
            }
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            os_unfair_lock_unlock(&s->smp->platform_lock);
            if (r.status) return r;
        }
    }
    if (negate) s->frame.rflags = arithmetic_flags(s->frame.rflags, 0, a, 0 - a, size, true);
    return OK;
}

// RCL and RCR: a rotation of size*8+1 bits, the carry on top.
static X86Step rotate_carry(Decode *d, Operand rm, unsigned size, unsigned count, bool right)
{
    uint64_t *flags = &d->cpu->frame.rflags, a;
    unsigned width = size * 8;
    TRY(access_op(d, rm, size, &a, false));
    if (size < 4) count %= width + 1;
    if (!count) return size == 4 && !rm.memory ? access_op(d, rm, 4, &a, true) : OK;
    __uint128_t v = a | (__uint128_t)(*flags & CF) << width, mask = ((__uint128_t)1 << (width + 1)) - 1;
    unsigned left = right ? width + 1 - count : count;
    v = ((v << left) | (v >> (width + 1 - left))) & mask;
    uint64_t result = (uint64_t)v & width_mask(size);
    bool carry = (v >> width) & 1, top = result >> (width - 1);
    TRY(access_op(d, rm, size, &result, true));
    bool over = right ? top ^ ((result >> (width - 2)) & 1) : top ^ carry;
    *flags = (*flags & ~(uint64_t)(CF | OF)) | (carry ? CF : 0) | (over ? OF : 0);
    return OK;
}

static X86Step execute(Decode *d)
{
    X86System *s = d->cpu;
    uint64_t *g = s->frame.gpr, *flags = &s->frame.rflags;
    uint64_t op, m, a, b;
    bool small = false, repeat = false, lock = false, f2 = false;
    for (;;) {
        TRY(fetch(d, 1, &op));
        if (op == 0xf0) lock = true;
        else if (op == 0x66) small = true;
        else if (op == 0xf2) f2 = true;
        else if (op == 0xf3) repeat = true;
        else if (op == 0x67 && (s->code64 || s->real_mode)) d->addr32 = true;
        else if (op == 0x2e && (s->code64 || user_mode(s) || s->real_mode)) {
            if (s->real_mode) d->cs_override = true;
        }
        else if (op == 0x65) d->gs = true;
        else break;
    }
    d->lock = lock;
    if (s->code64 && (op & 0xf0) == 0x40) {
        d->rex = op;
        TRY(fetch(d, 1, &op));
    }
#ifdef PT_XNU_PROFILE
    if (s->profile_opcode) *s->profile_opcode = op;
#endif
    if (d->addr32 && (op == 0xaa || op == 0xab || op == 0xa4 || op == 0xa5)) STOP;
    bool compare_string = (op & 0xf6) == 0xa6;
    if (f2 && op != 0x0f && !compare_string) STOP;
    if (repeat && op == 0x90 && !lock && !d->rex) return OK; // PAUSE
    if (repeat && !compare_string && op != 0xc3 && op != 0x0f && op != 0xaa && op != 0xab && op != 0xa4 && op != 0xa5 && op != 0xac && op != 0xad) STOP;
    unsigned size = d->rex & 8 ? 8 : s->real_mode ? (small ? 4 : 2) : (small ? 2 : 4);
    unsigned imm = size == 8 ? 4 : size;
    unsigned index = (op & 7) + ((d->rex & 1) << 3);
    if (d->scalar) {
        // Only instructions that touch GPRs, flags, RIP and normal RAM.
        // All RAM destinations are checked before committing the store.
        if (!(op<0x40 || (op>=0x50 && op<=0x5f) || op==0x63 ||
                     (op>=0x68 && op<=0x6b) || (op>=0x70 && op<=0x8d) ||
                     (op>=0xb0 && op<=0xc3) || op==0xc6 || op==0xc7 || op==0xc9 ||
                     op==0xe8 || op==0xe9 || op==0xeb || op==0xff))
            return (X86Step){.status=STEP_REDISPATCH};
    }
    if (op == 0x0f) {
        TRY(fetch(d, 1, &op));
#ifdef PT_XNU_PROFILE
        if (s->profile_opcode) *s->profile_opcode = 256 + op +
            256 * (f2 ? 2 : repeat ? 3 : small ? 1 : 0);
#endif
        if (d->scalar && !((op>=0x40 && op<0x50) || (op>=0x80 && op<0xa0) ||
                           op==0xaf || op==0xb6 || op==0xb7 || op==0xbe || op==0xbf))
            return (X86Step){.status=STEP_REDISPATCH};
        op |= 0x100;
        if (op == 0x13a) {
            TRY(fetch(d,1,&m));
            if (m==0x0f && !small && !lock && !repeat && !f2) return mmx_ssse3(d,true,0);
            if (!small || lock || repeat || f2) STOP;
            if (m>=8 && m<=11) return vector_round(d,m);
            if (m!=0x0f) return vector_sse4(d,true,(unsigned)m);
            return vector_op(d,0x13a,small,repeat,f2);
        }
        if ((op == 0x1f0 && f2 && !small && !repeat) || (op == 0x1c3 && !small && !repeat && !f2)) {
            // LDDQU: an unaligned load. MOVNTI: a store from a general register.
            if (lock || !(s->cr4 & 512) || (s->cr0 & 4)) STOP;
            if (op == 0x1f0 && (s->cr0 & 8)) return lazy_fpu(d);
            TRY(fetch(d,1,&m));
            Operand o;
            TRY(modrm(d,m,&o));
            if (!o.memory) STOP;
            uint64_t va=address(d,o)+(d->gs ? s->gs_base : 0);
            unsigned r=((m>>3)&7)|((d->rex&4)<<1);
            if (op == 0x1f0) return vector_memory(d,va,s->xmm[r],16,false);
            return vector_memory(d,va,&s->frame.gpr[r],d->rex&8 ? 8 : 4,true);
        }
        if (!small && !repeat && !f2 && op != 0x1f7 && mmx_opcode(op)) {
            if (lock) STOP;
            return mmx_op(d,op);
        }
        if (op == 0x138) {
            TRY(fetch(d,1,&m));
            if (!small && !lock && !repeat && !f2 && ssse3_opcode((unsigned)m)) return mmx_ssse3(d,false,(unsigned)m);
            if (!small || lock || repeat || f2) STOP;
            return vector_sse4(d,false,(unsigned)m);
        }
        if (!lock && ((op == 0x1f7 && !repeat && !f2) || (op == 0x1d6 && !small && repeat != f2) ||
                      ((op == 0x12a || op == 0x12c || op == 0x12d) && small && !repeat && !f2)))
            return mmx_exchange(d, (unsigned)op, small, f2);
        switch (op) {
        case 0x12e: case 0x12f:
            if (lock || f2 || repeat) STOP;
            return vector_op(d, op, small, repeat, f2);
        case 0x12a: case 0x12c: case 0x12d:
            if (lock || (!repeat && !f2)) STOP;
            return vector_op(d, op, small, repeat, f2);
        case 0x15d: case 0x15f: case 0x158: case 0x159: case 0x15c: case 0x15e:
        case 0x163: case 0x167: case 0x16b:
        case 0x1ea: case 0x1ee: case 0x1d5: case 0x1e5: case 0x1e4:
        case 0x1d1: case 0x1d2: case 0x1f1: case 0x1f2: case 0x1e1: case 0x1e2:
        case 0x1e8: case 0x1e9: case 0x1ec: case 0x1ed:
        case 0x1da: case 0x1de: case 0x1e0: case 0x1d8: case 0x1dc:
        case 0x1d9: case 0x1dd: case 0x1e3:
        case 0x1f6:
        case 0x1f5: case 0x1f4: case 0x1f3: case 0x1d3: case 0x1e7: case 0x12b: case 0x1e6: case 0x154: case 0x155: case 0x156: case 0x157:
        case 0x1c6: case 0x170: case 0x16e: case 0x17e: case 0x171: case 0x172: case 0x173: case 0x1d6:
        case 0x110: case 0x111: case 0x128: case 0x129: case 0x16f: case 0x17f:
        case 0x112: case 0x113: case 0x116: case 0x117:
        case 0x114: case 0x115:
        case 0x160: case 0x161: case 0x162: case 0x16c:
        case 0x168: case 0x169: case 0x16a: case 0x16d:
        case 0x164: case 0x165: case 0x166:
        case 0x17c: case 0x17d: case 0x1d0:
        case 0x152: case 0x153:
        case 0x1c5: case 0x1c4: case 0x150: case 0x151: case 0x1c2: case 0x15a: case 0x15b: case 0x175: case 0x176:
        case 0x1fc: case 0x1fd: case 0x1fe: case 0x1d4:
        case 0x1f8: case 0x1f9: case 0x1fa: case 0x1fb:
        case 0x1d7: case 0x174: case 0x1ef: case 0x1eb: case 0x1db: case 0x1df:
            if (lock) STOP;
            return vector_op(d, op, small, repeat, f2);
        }
        // TZCNT and LZCNT are BSF and BSR here: a processor without them
        // ignores the prefix, and compilers rely on that.
        if ((repeat && op != 0x1bc && op != 0x1bd) || f2) STOP;
    }
    if (user_mode(s)) {
        if (op == 0x101 && !lock && !small) {
            // SGDT/SIDT in the pre-UMIP guest, including Darwin's commpage.
            TRY(fetch(d,1,&m));
            if (m >= 0xc0 || (m&0x30)) STOP;
            Operand o;
            TRY(modrm(d,m,&o));
            uint16_t limit = m & 8 ? s->idt_limit : s->gdt_limit;
            uint64_t base = m & 8 ? s->idt : s->gdt;
            uint8_t bytes[10];
            memcpy(bytes,&limit,2);
            memcpy(bytes+2,&base,8);
            return vector_memory(d,address(d,o)+(d->gs?s->gs_base:0),bytes,s->code64 ? 10 : 6,true);
        }
        if ((op >= 0xe4 && op <= 0xe7) || (op >= 0xec && op <= 0xef) ||
            op == 0xf4 || op == 0xfa || op == 0xfb ||
            op == 0xcb || op == 0xcf || op == 0x100 || op == 0x101 ||
            op == 0x106 || op == 0x107 || op == 0x109 || op == 0x120 ||
            op == 0x122 || op == 0x130 || op == 0x132) {
            d->fault = FAULT_PROTECTION;
            STOP;
        }
    }
    if (op >= 0x1c8 && op <= 0x1cf) {
        if (lock || size == 2) STOP;
        index = (op & 7) + ((d->rex & 1) << 3);
        g[index] = size == 8 ? __builtin_bswap64(g[index]) : __builtin_bswap32(g[index]);
        return OK;
    }
    if (uncommon_opcode(s, op)) {
        if (lock) STOP;
        return uncommon(d, op, size, repeat);
    }
    bool lock_alu = (op < 0x38 && (op & 7) < 2) || op == 0xf6 || op == 0xf7 ||
                    op == 0x80 || op == 0x81 || op == 0x83 || op == 0xfe || op == 0xff;
    if (lock && !lock_alu && op != 0x1c7 && op != 0x86 && op != 0x87 && (op & ~1u) != 0x1c0 && (op & ~1u) != 0x1b0 &&
        op != 0x1ab && op != 0x1b3 && op != 0x1bb && op != 0x1ba) STOP;
    if ((op >= 0x70 && op < 0x80) || (op >= 0x180 && op < 0x190) ||
        op == 0xe8 || op == 0xe9 || op == 0xeb) {
        if (small) STOP;
        bool short_jump = op < 0x80 || op == 0xeb;
        TRY(fetch(d, short_jump ? 1 : 4, &a));
        if ((op >= 0xe8 && op <= 0xeb) || condition(op, *flags))
            return branch(d, d->pc + (short_jump ? (int8_t)a : (int32_t)a), op == 0xe8);
        return OK;
    }
    if (op >= 0xb0 && op < 0xc0) {
        if (op < 0xb8) size = 1;
        TRY(fetch(d, size, &a));
        return access_op(d, (Operand){ .reg = index }, size, &a, true);
    }
    if (!s->code64 && op>=0x40 && op<0x50) {
        uint64_t carry=*flags & CF;
        TRY(alu(d,op<0x48 ? 0 : 5,(Operand){.reg=index},1,size,false));
        *flags=(*flags & ~(uint64_t)CF)|carry;
        return OK;
    }
    if (op >= 0x50 && op < 0x60) {
        if (small) {
            if (op < 0x58) return push_sized(d, g[index], 2);
            TRY(pop_sized(d, &a, 2));
            return access_op(d, (Operand){ .reg = index }, 2, &a, true);
        }
        if (op < 0x58) return push(d, g[index]);
        TRY(pop(d, &a));
        g[index] = a;
        return OK;
    }
    if ((op < 0x40 && (op & 6) == 4) || op == 0xa8 || op == 0xa9) {
        if (!(op & 1)) size = imm = 1;
        TRY(fetch(d, imm, &a));
        if (size == 8) a = (int32_t)a;
        return alu(d, op >= 0xa8 ? 4 : op >> 3, (Operand){0}, a, size, op >= 0xa8);
    }
    switch (op) {
    case 0x134: { // SYSENTER from a compatibility-mode process
        uint16_t cs = s->sysenter[0] & 0xfffc;
        if (!user_mode(s) || s->code64 || !(s->efer & LMA) || !cs ||
            !canonical(s->sysenter[1]) || !canonical(s->sysenter[2])) STOP;
        s->code64=true;
        s->segment[1]=cs;
        s->segment[2]=cs+8;
        g[SP]=s->sysenter[1];
        *flags &= ~UINT64_C(0x30200);
        return branch(d,s->sysenter[2],false);
    }
    case 0x135: { // SYSEXIT to 32-bit user mode
        uint16_t cs = s->sysenter[0] & 0xfffc;
        if (user_mode(s) || !s->code64 || !cs || size!=4) STOP;
        s->code64=false;
        s->segment[1]=(cs+16)|3;
        s->segment[2]=(cs+24)|3;
        g[SP]=(uint32_t)g[CX];
        return branch(d,(uint32_t)g[DX],false);
    }
    case 0x105: { // SYSCALL leaves RSP for the guest entry stub to switch.
        uint16_t cs = (s->star >> 32) & 0xfffc;
        if (!s->code64 || !(s->efer & 1) || !cs || !canonical(s->lstar)) STOP;
        g[CX] = d->pc;
        g[11] = *flags & ~UINT64_C(65536);
        *flags = (g[11] & ~s->sfmask) | 2;
        s->segment[1] = cs;
        s->segment[2] = cs + 8;
        return branch(d, s->lstar, false);
    }
    case 0x107: { // SYSRETQ
        if (size != 8 || !(s->efer & 1) || !canonical(g[CX]) || (g[11] & 0x40100)) STOP;
        uint16_t base = (s->star >> 48) | 3;
        s->segment[1] = base + 16;
        s->segment[2] = base + 8;
        *flags = (g[11] & 0x203ed5) | 2;
        return branch(d, g[CX], false);
    }
    case 0x109: return OK; // WBINVD. No data, translation or instruction cache.
    case 0x106:
        s->cr0 &= ~UINT64_C(8);
        return OK;
    case 0x9b: {
        int vector=x86_wait_vector(s);
        if (vector<0) STOP;
        if (!vector) return OK;
        d->pc=s->frame.rip;
        return interrupt(d,(unsigned)vector,NULL,EXCEPTION);
    }
    case 0xd8: case 0xda: case 0xdb: case 0xdc: case 0xdd: case 0xde: case 0xdf: return x87(d,op);
    case 0x131: {
        uint64_t t = sys_now_ticks(s);
        g[AX] = (uint32_t)t;
        g[DX] = t >> 32;
        return OK;
    }
    case 0x1a2:
        x86_block_cpuid(s,d->mem);
        return OK;
    case 0x100: case 0x101: case 0x120: case 0x122: case 0x130: case 0x132:
        if ((!s->real_mode && small) || d->gs) STOP;
        return control(d, op & 255);
    case 0xea: {
        if (s->code64) STOP;
        uint64_t off = 0, sel = 0;
        TRY(fetch(d, size, &off));
        TRY(fetch(d, 2, &sel));
        if (s->cr0 & 1) {
            TRY(segment(d, 1, (uint16_t)sel));
            s->cs_base = 0;
            return branch(d, off, false);
        }
        s->segment[1] = (uint16_t)sel;
        s->cs_base = (uint64_t)(uint16_t)sel << 4;
        d->pc = (uint16_t)off;
        return OK;
    }
    case 0x98:
        if (size == 8) g[AX] = (int32_t)g[AX];
        else if (size == 4) g[AX] = (uint32_t)(int16_t)g[AX];
        else g[AX] = (g[AX] & ~UINT64_C(65535)) | (uint16_t)(int8_t)g[AX];
        return OK;
    case 0x99:
        a = (g[AX] >> (size * 8 - 1)) & 1 ? UINT64_MAX : 0;
        return access_op(d, (Operand){ .reg = DX }, size, &a, true);
    case 0x9d:
        if (small) STOP;
        TRY(pop(d, &a));
        if (a & (0x100 | 0x4000 | 0x40000)) STOP;
        if (user_mode(s)) a = (a & ~UINT64_C(0x3200)) | (*flags & 0x3200);
        *flags = (a & 0x203ed5) | 2;
        return OK;
    case 0x9c:
        if (small) STOP;
        return push(d, *flags & ~UINT64_C(0x30000));
    case 0x90: case 0x91: case 0x92: case 0x93:
    case 0x94: case 0x95: case 0x96: case 0x97:
        if (!index) return OK; // NOP preserves the high half of RAX.
        a=g[AX];
        b=g[index];
        TRY(access_op(d,(Operand){.reg=AX},size,&b,true));
        return access_op(d,(Operand){.reg=index},size,&a,true);
    case 0xee: case 0xec: case 0xe4: case 0xe6:
    case 0xef: case 0xed: case 0xe5: case 0xe7: {
        bool out = op & 2;
        unsigned bytes = !(op & 1) ? 1 : small ? 2 : 4;
        a = (uint16_t)g[DX];
        if (op < 0xe8) TRY(fetch(d, 1, &a));
        return port_transfer(d,a,bytes,out);
    }
    case 0xf4: return idle(d, false, false);
    case 0xfb:
        if (!(*flags & 512)) s->shadow = true;
        *flags |= 512;
        return OK;
    case 0xfa: *flags &= ~UINT64_C(512); return OK;
    case 0xfc: *flags &= ~(uint64_t)DF; return OK;
    case 0x68: case 0x6a:
        if (small) {
            TRY(fetch(d, op == 0x68 ? 2 : 1, &a));
            return push_sized(d, op == 0x68 ? a : (uint64_t)(int8_t)a, 2);
        }
        TRY(fetch(d, op == 0x68 ? 4 : 1, &a));
        return push(d, op == 0x68 ? (int32_t)a : (int8_t)a);
    case 0xcc: return interrupt(d, 3, NULL, SOFTWARE);
    case 0xcd:
        TRY(fetch(d, 1, &a));
        return interrupt(d, a, NULL, SOFTWARE);
    case 0xcf:
        if (size!=8) STOP;
        return interrupt_return(d);
    case 0xc9:
        if (small) STOP;
        g[SP] = narrow(d, g[BP]);
        return pop(d, &g[BP]);
    case 0xc2:
        if (small) STOP;
        TRY(fetch(d,2,&b));
        TRY(pop(d,&a));
        g[SP]=narrow(d,g[SP]+b);
        return branch(d,a,false);
    case 0xc3: case 0xcb:
        if (small || (op == 0xcb && s->code64)) STOP;
        TRY(pop(d, &a));
        if (op == 0xcb) {
            TRY(pop(d, &b));
            TRY(segment(d, 1, b));
        }
        return branch(d, a, false);
    case 0xa0: case 0xa1: case 0xa2: case 0xa3: {
        TRY(fetch(d, s->code64 && !d->addr32 ? 8 : 4, &a));
        if (d->gs) a += s->gs_base;
        if (!(op&1)) size=1;
        b=g[AX];
        if (op&2) return data(d,a,size,&b,true);
        TRY(data(d,a,size,&b,false));
        return access_op(d,(Operand){0},size,&b,true);
    }
    case 0xfd: *flags |= DF; return OK;
    case 0xa6: case 0xa7: case 0xae: case 0xaf: {
        if (d->addr32 || (f2 && repeat)) STOP;
        if ((repeat || f2) && !narrow(d,g[CX])) return OK;
        if (!(op&1)) size=1;
        a=g[AX] & width_mask(size);
        uint64_t delta = *flags & DF ? -(uint64_t)size : size;
        if (op<0xae) {
            TRY(data(d,narrow(d,g[SI])+(d->gs?s->gs_base:0),size,&a,false));
            g[SI]=narrow(d,g[SI]+delta);
        }
        TRY(data(d,narrow(d,g[DI]),size,&b,false));
        g[DI]=narrow(d,g[DI]+delta);
        *flags=arithmetic_flags(*flags,a,b,a-b,size,true);
        if ((repeat || f2) && (g[CX]=narrow(d,g[CX]-1)) && !!(*flags&ZF)==repeat)
            d->pc=s->frame.rip;
        return OK;
    }
    case 0xa4: case 0xa5: case 0xaa: case 0xab:
        if (repeat && !narrow(d, g[CX])) return OK;
        if (!(op & 1)) size = 1;
        a = g[AX];
        if (op < 0xaa) {
            TRY(data(d, narrow(d, g[SI]) + (d->gs ? s->gs_base : 0), size, &a, false));
            g[SI] = narrow(d, *flags & DF ? g[SI] - size : g[SI] + size);
        }
        TRY(data(d, narrow(d, g[DI]), size, &a, true));
        g[DI] = narrow(d, *flags & DF ? g[DI] - size : g[DI] + size);
        if (repeat && (g[CX] = narrow(d, g[CX] - 1)))
            d->pc = s->frame.rip;
        return OK;
    default: break;
    }
    TRY(fetch(d, 1, &m));
    unsigned field = (m >> 3) & 7;
    Operand rm, reg = { .reg = field + ((d->rex & 4) << 1) };
    // POP forms its address with the incremented stack pointer. A fault
    // leaves the old one: the caller restarts from its copy.
    if (op == 0x8f) g[SP] = narrow(d, g[SP] + (small ? 2 : s->code64 ? 8 : 4));
    TRY(modrm(d, m, &rm));
    if (lock && (!rm.memory || (op == 0xff && field > 1) || ((op == 0xf6 || op == 0xf7) && field != 2 && field != 3) ||
                 ((op == 0x80 || op == 0x81 || op == 0x83) && field == 7)))
        STOP;
    if (op < 0x40 && (op & 7) < 4) {
        if (!(op & 1)) size = 1;
        TRY(access_op(d, op & 2 ? rm : reg, size, &b, false));
        return alu(d, op >> 3, op & 2 ? reg : rm, b, size, false);
    }
    if (op >= 0x140 && op < 0x150) {
        TRY(access_op(d, rm, size, &a, false));
        if (!condition(op, *flags)) a = g[reg.reg];
        return access_op(d, reg, size, &a, true);
    }
    if (op >= 0x190 && op < 0x1a0) {
        a = condition(op, *flags);
        return access_op(d, rm, 1, &a, true);
    }
    switch (op) {
    case 0x1a3: case 0x1ab: case 0x1b3: case 0x1bb: case 0x1ba: { // BT, BTS, BTR, BTC
        unsigned kind = op == 0x1ba ? field : (op >> 3) & 7;
        if (kind < 4 || (lock && (!rm.memory || kind == 4))) STOP;
        if (op == 0x1ba) {
            TRY(fetch(d, 1, &b));
        } else {
            b = g[reg.reg];
            if (rm.memory) {
                int64_t bit = size == 8 ? (int64_t)b : size == 4 ? (int32_t)b : (int16_t)b;
                rm.base += (uint64_t)(bit >> 3) & ~(uint64_t)(size - 1);
            }
        }
        uint64_t mask = UINT64_C(1) << (b & (size * 8 - 1));
        if (lock && s->smp && rm.memory && kind != 4) {
            uint64_t va = address(d, rm) + (d->gs ? s->gs_base : 0);
            X86Operand mo;
            TRY(smp_resolve_ram_write(d, va, size, &mo));
            if (mo.first_bytes == size && !(mo.physical[0] & (size - 1))) {
                uint8_t *ram = d->mem->ram + mo.physical[0];
                a = smp_load_size(ram, size);
                for (;;) {
                    uint64_t nv = kind == 5 ? a | mask : kind == 6 ? a & ~mask : a ^ mask;
                    if (smp_cas_size(ram, size, &a, nv)) break;
                }
                snoop(s, mo.physical[0], size);
                x86_smp_notify_write_pfn(s->smp, s->apic_id, mo.physical[0] >> 12);
            } else {
                os_unfair_lock_lock(&s->smp->platform_lock);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                { X86Step rd_ = access_op(d, rm, size, &a, false); if (rd_.status) { os_unfair_lock_unlock(&s->smp->platform_lock); return rd_; } }
                uint64_t nv = kind == 5 ? a | mask : kind == 6 ? a & ~mask : a ^ mask;
                X86Step wr = access_op(d, rm, size, &nv, true);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                os_unfair_lock_unlock(&s->smp->platform_lock);
                if (wr.status) return wr;
            }
            *flags = (*flags & ~(uint64_t)CF) | (a & mask ? CF : 0);
            return OK;
        }
        TRY(access_op(d, rm, size, &a, false));
        *flags = (*flags & ~(uint64_t)CF) | (a & mask ? CF : 0);
        if (kind == 4) return OK;
        a = kind == 5 ? a | mask : kind == 6 ? a & ~mask : a ^ mask;
        return access_op(d, rm, size, &a, true);
    }
    case 0x1c7: {
        if (field!=1 || !rm.memory) STOP;
        bool match;
        if (size==8) {
            uint64_t pair[2];
            uint64_t va=address(d,rm)+(d->gs?s->gs_base:0);
            if (va&15) STOP;
            if (s->smp) {
                X86Operand mo;
                TRY(smp_resolve_ram_write(d, va, 16, &mo));
                __uint128_t exp128 = ((__uint128_t)g[DX] << 64) | g[AX];
                __uint128_t new128 = ((__uint128_t)g[CX] << 64) | g[BX];
                match = __atomic_compare_exchange_n((__uint128_t *)(d->mem->ram + mo.physical[0]),
                                                    &exp128, new128, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                snoop(s, mo.physical[0], 16);
                x86_smp_notify_write_pfn(s->smp, s->apic_id, mo.physical[0] >> 12);
                if (!match) { g[AX] = (uint64_t)exp128; g[DX] = (uint64_t)(exp128 >> 64); }
            } else {
                TRY(vector_memory(d,va,pair,16,false));
                match=pair[0]==g[AX] && pair[1]==g[DX];
                if (match) { pair[0]=g[BX]; pair[1]=g[CX]; }
                TRY(vector_memory(d,va,pair,16,true));
                if (!match) { g[AX]=pair[0]; g[DX]=pair[1]; }
            }
        } else {
            if (s->smp) {
                uint64_t va = address(d, rm) + (d->gs ? s->gs_base : 0);
                X86Operand mo;
                TRY(smp_resolve_ram_write(d, va, 8, &mo));
                uint64_t exp64 = (g[DX] << 32) | (uint32_t)g[AX];
                uint64_t new64 = (g[CX] << 32) | (uint32_t)g[BX];
                if (mo.first_bytes == 8 && !(mo.physical[0] & 7)) {
                    match = __atomic_compare_exchange_n((uint64_t *)(d->mem->ram + mo.physical[0]),
                                                        &exp64, new64, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                    snoop(s, mo.physical[0], 8);
                    x86_smp_notify_write_pfn(s->smp, s->apic_id, mo.physical[0] >> 12);
                    if (!match) { g[AX] = (uint32_t)exp64; g[DX] = exp64 >> 32; }
                } else {
                    os_unfair_lock_lock(&s->smp->platform_lock);
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    { X86Step rd_ = access_op(d, rm, 8, &a, false); if (rd_.status) { os_unfair_lock_unlock(&s->smp->platform_lock); return rd_; } }
                    match = a == exp64;
                    b = match ? new64 : a;
                    X86Step wr = access_op(d, rm, 8, &b, true);
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    os_unfair_lock_unlock(&s->smp->platform_lock);
                    if (wr.status) return wr;
                    if (!match) { g[AX] = (uint32_t)a; g[DX] = a >> 32; }
                }
            } else {
                TRY(access_op(d,rm,8,&a,false));
                match=a==((g[DX]<<32)|(uint32_t)g[AX]);
                b=match ? (g[CX]<<32)|(uint32_t)g[BX] : a;
                TRY(access_op(d,rm,8,&b,true));
                if (!match) { g[AX]=(uint32_t)a; g[DX]=a>>32; }
            }
        }
        *flags=(*flags & ~(uint64_t)ZF) | (match ? ZF : 0);
        return OK;
    }
    case 0x1c0: case 0x1b0: case 0x1c1: case 0x1b1: {
        if (!(op&1)) size = 1;
        TRY(access_op(d, reg, size, &b, false));
        if (s->smp && rm.memory) {
            uint64_t va = address(d, rm) + (d->gs ? s->gs_base : 0);
            X86Operand mo;
            TRY(smp_resolve_ram_write(d, va, size, &mo));
            if (mo.first_bytes == size && !(mo.physical[0] & (size - 1))) {
                uint8_t *ram = d->mem->ram + mo.physical[0];
                if (op >= 0x1c0) {
                    a = smp_load_size(ram, size);
                    uint64_t sum;
                    for (;;) {
                        sum = (a + b) & width_mask(size);
                        if (smp_cas_size(ram, size, &a, sum)) break;
                    }
                    snoop(s, mo.physical[0], size);
                    x86_smp_notify_write_pfn(s->smp, s->apic_id, mo.physical[0] >> 12);
                    *flags = arithmetic_flags(*flags, a, b, sum, size, false);
                    return access_op(d, reg, size, &a, true);
                }
                uint64_t expected = g[AX] & width_mask(size);
                a = expected;
                bool ok = smp_cas_size(ram, size, &a, b & width_mask(size));
                snoop(s, mo.physical[0], size);
                x86_smp_notify_write_pfn(s->smp, s->apic_id, mo.physical[0] >> 12);
                *flags = arithmetic_flags(*flags, expected, a, expected - a, size, true);
                if (!ok) return access_op(d, (Operand){0}, size, &a, true);
                return OK;
            }
            os_unfair_lock_lock(&s->smp->platform_lock);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            { X86Step rd_ = access_op(d, rm, size, &a, false); if (rd_.status) { os_unfair_lock_unlock(&s->smp->platform_lock); return rd_; } }
            if (op >= 0x1c0) {
                uint64_t sum = a + b;
                X86Step wr = access_op(d, rm, size, &sum, true);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                os_unfair_lock_unlock(&s->smp->platform_lock);
                if (wr.status) return wr;
                *flags = arithmetic_flags(*flags, a, b, sum, size, false);
                return access_op(d, reg, size, &a, true);
            }
            uint64_t expected = g[AX] & width_mask(size);
            X86Step wr = access_op(d, rm, size, expected == a ? &b : &a, true);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            os_unfair_lock_unlock(&s->smp->platform_lock);
            if (wr.status) return wr;
            *flags = arithmetic_flags(*flags, expected, a, expected - a, size, true);
            if (expected != a) return access_op(d, (Operand){0}, size, &a, true);
            return OK;
        }
        TRY(access_op(d, rm, size, &a, false));
        if (op >= 0x1c0) {
            uint64_t sum = a + b;
            TRY(access_op(d, rm, size, &sum, true));
            *flags = arithmetic_flags(*flags, a, b, sum, size, false);
            return access_op(d, reg, size, &a, true);
        }
        uint64_t expected = g[AX] & width_mask(size);
        TRY(access_op(d, rm, size, expected == a ? &b : &a, true));
        *flags = arithmetic_flags(*flags, expected, a, expected - a, size, true);
        if (expected != a)
            return access_op(d, (Operand){0}, size, &a, true);
        return OK;
    }
    case 0x1af: case 0x69: case 0x6b: {
        if (op == 0x1af) b = g[reg.reg];
        else {
            TRY(fetch(d, op == 0x69 ? (small ? 2 : 4) : 1, &b));
            b = op == 0x6b ? (int8_t)b : small ? (int16_t)b : (int32_t)b;
        }
        TRY(access_op(d, rm, size, &a, false));
        __int128 product = (__int128)(size == 8 ? (int64_t)a : size == 2 ? (int16_t)a : (int32_t)a) *
                            (size == 8 ? (int64_t)b : size == 2 ? (int16_t)b : (int32_t)b);
        a = (uint64_t)product;
        bool overflow = product != (size == 8 ? (int64_t)a : size == 2 ? (int16_t)a : (int32_t)a);
        *flags = (*flags & ~(uint64_t)(CF | OF)) | (overflow ? CF | OF : 0);
        return access_op(d, reg, size, &a, true);
    }
    case 0xd9:
        return x87_special(d,m,rm,small,address(d,rm)+(d->gs ? s->gs_base : 0));
    case 0x1ae:
        if (small) STOP;
#ifdef PT_XNU_PROFILE
        if (rm.memory) s->precise_ae[field]++;
        else if (m==0xe8 || m==0xf0 || m==0xf8) s->precise_ae[field+3]++;
#endif
        if (!rm.memory) {
            if (m != 0xe8 && m != 0xf0 && m != 0xf8) STOP;
            if (s->smp) __atomic_thread_fence(__ATOMIC_SEQ_CST);
            return OK;
        }
        return fx_memory(d,address(d,rm)+(d->gs ? s->gs_base : 0),field);
    case 0x118: // PREFETCH hints consume the address, without a faulting load.
        if (lock || !rm.memory || field>3) STOP;
        return OK;
    case 0x11f:
        if (field) STOP;
        return OK; // Multi-byte NOP consumes addressing bytes only.
    case 0x1bc: case 0x1bd:
        TRY(access_op(d, rm, size, &a, false));
        if (!a) { *flags |= ZF; return OK; }
        *flags &= ~(uint64_t)ZF;
        b = op == 0x1bc ? __builtin_ctzll(a) : 63 - __builtin_clzll(a);
        return access_op(d, reg, size, &b, true);
    case 0x86: case 0x87:
        if (op == 0x86) size = 1;
        if (s->smp && rm.memory) {
            TRY(access_op(d, reg, size, &b, false));
            uint64_t va = address(d, rm) + (d->gs ? s->gs_base : 0);
            X86Operand mo;
            TRY(smp_resolve_ram_write(d, va, size, &mo));
            if (mo.first_bytes == size && !(mo.physical[0] & (size - 1))) {
                uint8_t *ram = d->mem->ram + mo.physical[0];
                if (size == 1) a = __atomic_exchange_n(ram, (uint8_t)b, __ATOMIC_SEQ_CST);
                else if (size == 2) a = __atomic_exchange_n((uint16_t *)ram, (uint16_t)b, __ATOMIC_SEQ_CST);
                else if (size == 4) a = __atomic_exchange_n((uint32_t *)ram, (uint32_t)b, __ATOMIC_SEQ_CST);
                else a = __atomic_exchange_n((uint64_t *)ram, b, __ATOMIC_SEQ_CST);
                snoop(s, mo.physical[0], size);
                x86_smp_notify_write_pfn(s->smp, s->apic_id, mo.physical[0] >> 12);
                return access_op(d, reg, size, &a, true);
            }
            os_unfair_lock_lock(&s->smp->platform_lock);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            { X86Step rd_ = access_op(d, rm, size, &a, false); if (rd_.status) { os_unfair_lock_unlock(&s->smp->platform_lock); return rd_; } }
            X86Step wr = access_op(d, rm, size, &b, true);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            os_unfair_lock_unlock(&s->smp->platform_lock);
            if (wr.status) return wr;
            return access_op(d, reg, size, &a, true);
        }
        TRY(access_op(d, rm, size, &a, false));
        TRY(access_op(d, reg, size, &b, false));
        TRY(access_op(d, rm, size, &b, true));
        return access_op(d, reg, size, &a, true);
    case 0x8c:
        if (field > 5 || (d->rex & 4)) STOP;
        a = s->segment[field];
        return access_op(d, rm, rm.memory ? 2 : size, &a, true);
    case 0x8e:
        if (field == 1 || field > 5) STOP;
        TRY(access_op(d, rm, 2, &a, false));
        return segment(d, field, a);
    case 0x8d:
        if (!rm.memory) STOP;
        a = address(d, rm);
        return access_op(d, reg, size, &a, true);
    case 0x8f: { // POP r/m: the stack pointer has already moved, see above
        if (field) STOP;
        unsigned n = small ? 2 : s->code64 ? 8 : 4;
        TRY(data(d, narrow(d, g[SP] - n), n, &a, false));
        return access_op(d, rm, n, &a, true);
    }
    case 0x88: case 0x89: case 0x8a: case 0x8b:
        if (!(op & 1)) size = 1;
        TRY(access_op(d, op & 2 ? rm : reg, size, &a, false));
        return access_op(d, op & 2 ? reg : rm, size, &a, true);
    case 0x1be: case 0x1bf:
        TRY(access_op(d, rm, op == 0x1be ? 1 : 2, &a, false));
        a = op == 0x1be ? (int8_t)a : (int16_t)a;
        return access_op(d, reg, size, &a, true);
    case 0x63: case 0x1b6: case 0x1b7:
        if (op == 0x63 && size != 8) STOP;
        TRY(access_op(d, rm, op == 0x63 ? 4 : op == 0x1b6 ? 1 : 2, &a, false));
        if (op == 0x63) a = (int32_t)a;
        return access_op(d, reg, size, &a, true);
    case 0xc6: case 0xc7:
        if (field) STOP;
        if (op == 0xc6) size = imm = 1;
        TRY(fetch(d, imm, &a));
        if (size == 8) a = (int32_t)a;
        return access_op(d, rm, size, &a, true);
    case 0x80: case 0x81: case 0x83:
        if (op == 0x80) size = 1;
        TRY(fetch(d, op == 0x81 ? imm : 1, &a));
        if (op == 0x83) a = (int8_t)a;
        else if (size == 8) a = (int32_t)a;
        return alu(d, field, rm, a, size, false);
    case 0xf6: case 0xf7:
#ifdef PT_XNU_PROFILE
        if (op==0xf7 && !s->code64 && user_mode(s)) x86_f7_u32[size==4][field]++;
#endif
        if (op == 0xf6) size = imm = 1;
        if (field == 0) {
            TRY(fetch(d, imm, &a));
            if (size == 8) a = (int32_t)a;
            return alu(d, 4, rm, a, size, true);
        }
        if ((field==4 || field==5) && size<=2) {
            TRY(access_op(d,rm,size,&a,false));
            int64_t product = field==4 ? (int64_t)((g[AX]&width_mask(size))*a) :
                size==1 ? (int8_t)g[AX]*(int8_t)a : (int16_t)g[AX]*(int16_t)a;
            bool over = field==4 ? product>(int64_t)width_mask(size) :
                        product!=(size==1 ? (int8_t)product : (int16_t)product);
            uint64_t low=(uint16_t)product, high=(uint16_t)((uint64_t)product>>16);
            TRY(access_op(d,(Operand){0},2,&low,true));
            if (size==2) TRY(access_op(d,(Operand){.reg=DX},2,&high,true));
            *flags = (*flags & ~(uint64_t)(CF|OF)) | (over ? CF|OF : 0);
            return OK;
        }
        if (field == 6 && size <= 2) {
            TRY(access_op(d,rm,size,&a,false));
            uint32_t value = size==1 ? (uint16_t)g[AX] :
                             ((uint32_t)g[DX]<<16) | (uint16_t)g[AX];
            if (!a || value/a > width_mask(size)) DIVIDE_ERROR;
            uint64_t q=value/a, r=value%a;
            if (size==1) q |= r<<8;
            else TRY(access_op(d,(Operand){.reg=DX},2,&r,true));
            return access_op(d,(Operand){0},2,&q,true);
        }
        if (field == 5 && size >= 4) {
            TRY(access_op(d, rm, size, &a, false));
            __int128 product = (__int128)(size == 4 ? (int32_t)a : (int64_t)a) *
                               (size == 4 ? (int32_t)g[AX] : (int64_t)g[AX]);
            g[AX] = (uint64_t)product & width_mask(size);
            g[DX] = (uint64_t)((__uint128_t)product >> (size * 8)) & width_mask(size);
            bool over = product != (size == 4 ? (int32_t)g[AX] : (int64_t)g[AX]);
            *flags = (*flags & ~(uint64_t)(CF | OF)) | (over ? CF | OF : 0);
            return OK;
        }
        if (field == 4 && size >= 4) {
            TRY(access_op(d, rm, size, &a, false));
            __uint128_t product = (__uint128_t)(g[AX] & width_mask(size)) * a;
            g[AX] = (uint64_t)product & width_mask(size);
            g[DX] = product >> (size * 8);
            *flags = (*flags & ~(uint64_t)(CF | OF)) | (g[DX] ? CF | OF : 0);
            return OK;
        }
        if (field == 7 && size >= 4) {
            TRY(access_op(d, rm, size, &a, false));
            int64_t divisor = size == 4 ? (int32_t)a : (int64_t)a;
            __uint128_t bits = ((__uint128_t)g[DX] << (size * 8)) |
                               (g[AX] & width_mask(size));
            __int128 dividend = size == 4 ? (int64_t)bits : (__int128)bits;
            if (!divisor || (divisor == -1 && bits == ((__uint128_t)1 << 127))) DIVIDE_ERROR;
            __int128 quotient = dividend / divisor;
            if (quotient != (size == 4 ? (int32_t)quotient : (int64_t)quotient)) DIVIDE_ERROR;
            g[AX] = (uint64_t)quotient & width_mask(size);
            g[DX] = (uint64_t)(dividend % divisor) & width_mask(size);
            return OK;
        }
        if (field == 6 && size >= 4) {
            TRY(access_op(d, rm, size, &a, false));
            uint64_t hi = g[DX] & width_mask(size);
            if (hi >= a) DIVIDE_ERROR; // zero divisor included
            __uint128_t dividend = ((__uint128_t)hi << (size * 8)) |
                                   (g[AX] & width_mask(size));
            g[AX] = dividend / a;
            g[DX] = dividend % a;
            return OK;
        }
        if (lock) return locked_unary(d, rm, size, field == 3);
        if (field == 3) {
            TRY(access_op(d, rm, size, &a, false));
            b = -a;
            *flags = arithmetic_flags(*flags, 0, a, b, size, true);
            return access_op(d, rm, size, &b, true);
        }
        if (field == 2) {
            TRY(access_op(d, rm, size, &a, false));
            a = ~a;
            return access_op(d, rm, size, &a, true);
        }
        STOP;
    case 0x84: case 0x85:
        if (op == 0x84) size = 1;
        TRY(access_op(d, reg, size, &a, false));
        return alu(d, 4, rm, a, size, true);
    case 0xfe: case 0xff:
        if (op == 0xfe) {
            if (field > 1) STOP;
            size = 1;
        }
        if (field <= 1) {
            a = *flags & CF;
            TRY(alu(d, field ? 5 : 0, rm, 1, size, false));
            *flags = (*flags & ~(uint64_t)CF) | a;
            return OK;
        }
        if (small && field == 6) {
            TRY(access_op(d, rm, 2, &a, false));
            return push_sized(d, a, 2);
        }
        if (small || (field != 2 && field != 4 && field != 6)) STOP;
        TRY(access_op(d, rm, s->code64 ? 8 : 4, &a, false));
        if (field == 6) return push(d, a);
        return branch(d, a, field == 2);
    case 0x1a4: case 0x1a5: case 0x1ac: case 0x1ad: {
        b = g[CX];
        if (!(op & 1)) TRY(fetch(d, 1, &b));
        b &= size == 8 ? 63 : 31;
        TRY(access_op(d, rm, size, &a, false));
        if (!b) return size == 4 && !rm.memory ? access_op(d, rm, 4, &a, true) : OK;
        unsigned rest = (size*8-b) & (size == 8 ? 63 : 31);
        uint64_t src = g[reg.reg] & width_mask(size);
        uint64_t value, carry_bits = a;
        if (size == 2) {
            // Word shifts also use five count bits. Continue rotating the
            // pair for architecturally undefined counts above 16.
            uint32_t pair = (uint32_t)(a | (src << 16));
            unsigned r = op & 8 ? b : 32-b;
            value = (uint16_t)((pair >> r) | (pair << (32-r)));
            carry_bits = pair;
        } else {
            value = (op&8 ? (a >> b) | (src << rest) : (a << b) | (src >> rest)) & width_mask(size);
        }
        TRY(access_op(d, rm, size, &value, true));
        *flags = arithmetic_flags(*flags, value, 0, value, size, false) |
                 ((carry_bits >> (op&8 ? b-1 : rest)) & CF) | ((a ^ value) >> (size * 8 - 1) ? OF : 0);
        return OK;
    }
    case 0xd0: case 0xd2: case 0xd3: case 0xc0: case 0xc1: case 0xd1: {
        if (!(op & 1)) size = 1;
        if (field == 6) STOP;
        b = (op & ~1u) == 0xd2 ? g[CX] : 1;
        if (op == 0xc0 || op == 0xc1) TRY(fetch(d, 1, &b));
        b &= size == 8 ? 63 : 31;
        if (field == 2 || field == 3) return rotate_carry(d, rm, size, b, field == 3);
        TRY(access_op(d, rm, size, &a, false));
        if (!b) return size == 4 && !rm.memory ? access_op(d, rm, 4, &a, true) : OK;
        if (b >= size * 8 && field >= 4) { // 8 and 16 bits: shifted out
            bool sign = field == 7 && a >> (size * 8 - 1);
            bool last = field == 7 ? sign : b == size * 8 && (field == 4 ? a & 1 : a >> (size * 8 - 1));
            uint64_t gone = sign ? width_mask(size) : 0;
            TRY(access_op(d, rm, size, &gone, true));
            *flags = arithmetic_flags(*flags, gone, 0, gone, size, false) | (last ? CF : 0);
            return OK;
        }
        if (field <= 1) {
            unsigned width = size * 8;
            if (!(b %= width)) { // whole turns: the value stays
                bool carry = field == 0 ? a & 1 : a >> (width - 1);
                *flags = (*flags & ~(uint64_t)(CF | OF)) | (carry ? CF : 0);
                return OK;
            }
            unsigned count = field == 0 ? b : width - b;
            uint64_t result = ((a << count) | (a >> (width - count))) & width_mask(size);
            bool carry = field == 0 ? result & 1 : result >> (width - 1);
            TRY(access_op(d, rm, size, &result, true));
            *flags = (*flags & ~(uint64_t)(CF | OF)) | (carry ? CF : 0) |
                     ((result ^ a) >> (width - 1) ? OF : 0);
            return OK;
        }
        uint64_t result = (field == 4 ? a << b : a >> b) & width_mask(size);
        if (field == 7 && (a >> (size * 8 - 1)))
            result |= width_mask(size) ^ (width_mask(size) >> b);
        bool carry = (a >> (field == 4 ? size * 8 - b : b - 1)) & 1;
        TRY(access_op(d, rm, size, &result, true));
        *flags = arithmetic_flags(*flags, result, 0, result, size, false) |
                 (carry ? CF : 0) | ((a ^ result) >> (size * 8 - 1) ? OF : 0);
        return OK;
    }
    default: STOP;
    }
}

// Interrupts from ring 3 use RSP0 from the guest TSS. Resolve the
// complete frame before making the first byte visible.
static X86Step interrupt(Decode *d, unsigned vector, const X86Step *pf, enum Entry entry)
{
    X86System *s = d->cpu;
    unsigned off = 16 * vector;
    bool user = user_mode(s);
    if ((!s->code64 && !user) || off + 15 > s->idt_limit) STOP;
    uint16_t saved_cs = s->segment[1];
    if (user) s->segment[1] = 0; // Implicit IDT/GDT/TSS reads are privileged.
    uint64_t lo, hi;
    TRY(data(d, s->idt + off, 8, &lo, false));
    TRY(data(d, s->idt + off + 8, 8, &hi, false));
    uint16_t cs = lo >> 16;
    if ((user && entry == SOFTWARE && ((lo >> 45) & 3) != 3) ||
        (!user && cs != saved_cs) ||
        ((lo >> 32) & 0x9eff) != 0x8e00 || hi >> 32) STOP;
    uint64_t target = (hi << 32) | ((lo >> 32) & 0xffff0000) | (lo & 0xffff);
    uint64_t sp = s->frame.gpr[SP];
    uint64_t frame[] = { pf ? pf->error : 0, d->pc, saved_cs,
                         s->frame.rflags | (pf ? 65536 : 0), sp, s->segment[2] };
    if (user) {
        TRY(segment(d, 1, cs));
        TRY(kernel_stack(d, &sp));
        s->segment[2] = 0;
    }
    size_t bytes = sizeof(frame) - (pf ? 0 : 8);
    uint64_t start = (sp & ~UINT64_C(15)) - bytes;
    if (!canonical(target)) STOP;
    TRY(vector_memory(d,start,frame + !pf,bytes,true));
    s->frame.gpr[SP] = start;
    s->frame.rflags &= ~UINT64_C(0x34100);
    if (!(lo & (1ull << 40))) s->frame.rflags &= ~UINT64_C(512);
    if (pf) {
        if (vector == 14) {
            s->cr2 = pf->address;
            ++s->page_faults;
        }
    } else if (entry == EXTERNAL) {
        if (s->smp) {
            if (vector != 2) {
                __atomic_fetch_and(&s->smp->vcpu[s->apic_id].irr[vector >> 5], ~(1u << (vector & 31)), __ATOMIC_ACQ_REL);
                s->lapic_isr[vector >> 5] |= 1u << (vector & 31);
                __atomic_fetch_or(&s->smp->vcpu[s->apic_id].isr[vector >> 5], 1u << (vector & 31), __ATOMIC_ACQ_REL);
            }
        } else {
            s->in_service = s->pending;
            s->pending = 0;
        }
        s->interrupts++;
    }
    d->pc = target;
    return OK;
}

static unsigned smp_ioapic_target(X86SMP *p, uint32_t route_lo, uint32_t route_hi)
{
    unsigned dest = route_hi >> 24;
    bool logical = ((route_lo >> 11) & 1u) != 0;
    unsigned mask = smp_resolve_dest(p, 0, dest, logical, 0);
    return mask ? (unsigned)__builtin_ctz(mask) : 0u;
}

static X86Step poll_events(X86System *next)
{
    if (next->smp) {
        X86SMP *p = next->smp;
        uint64_t now = x86_smp_now_ticks(p);
        next->ticks = now;
        if (next->deadline && now >= next->deadline) {
            if ((next->svr & 256) && !(next->lvt[0] & 65536))
                x86_smp_raise_irq(p, next->apic_id, next->lvt[0] & 255);
            if (next->lvt[0] & (1u << 17)) {
                uint64_t period = (uint64_t)next->timer_initial * timer_scale(next);
                next->deadline = period ? (next->deadline + period > now ? next->deadline + period : now + period) : 0;
            } else {
                next->deadline = 0;
            }
        }
        uint64_t hpet_due = __atomic_load_n(&p->hpet_next_ticks, __ATOMIC_ACQUIRE);
        bool need_hpet = hpet_due && now >= hpet_due;
        bool need_bus = next->bus && __atomic_load_n(&next->bus->levels, __ATOMIC_ACQUIRE) != 0;
        if (need_hpet || need_bus) {
            os_unfair_lock_lock(&p->platform_lock);
            if (p->hpet_enabled) {
                unsigned i = 0;
                uint64_t when = next_hpet_locked(next, &i);
                if (when && now >= when) {
                    unsigned irq = (p->hpet_mode[i] >> 9) & 31;
                    if (p->hpet_legacy && i < 2) irq = i ? 8 : 2;
                    if (p->hpet_mode[i] & 2) p->hpet_status |= 1u << i;
                    if (irq < 24) {
                        uint32_t route = p->routes[irq * 2], route_hi = p->routes[irq * 2 + 1];
                        if (!(route & 65536) && (route & 255) >= 16) {
                            unsigned target = smp_ioapic_target(p, route, route_hi);
                            x86_smp_raise_irq(p, target, route & 255);
                        }
                    }
                    p->hpet_fired[i] = true;
                    smp_refresh_hpet_next_locked(next);
                }
            }
            if (next->bus) {
                uint32_t lines = __atomic_load_n(&next->bus->levels, __ATOMIC_ACQUIRE) & 0xffffffu;
                while (lines) {
                    unsigned pin = (unsigned)__builtin_ctz(lines);
                    lines &= lines - 1;
                    uint32_t route = p->routes[2 * pin], route_hi = p->routes[2 * pin + 1];
                    if (route & 0x10000u) continue;
                    unsigned vec = route & 255u;
                    if (vec < 16) continue;
                    unsigned target = smp_ioapic_target(p, route, route_hi);
                    // Only inject on target if not already pending or in-service on target.
                    uint32_t bit = 1u << (vec & 31);
                    uint32_t irr = __atomic_load_n(&p->vcpu[target].irr[vec >> 5], __ATOMIC_ACQUIRE);
                    uint32_t isr = __atomic_load_n(&p->vcpu[target].isr[vec >> 5], __ATOMIC_ACQUIRE);
                    if (!((irr | isr) & bit)) x86_smp_raise_irq(p, target, (uint8_t)vec);
                }
            }
            os_unfair_lock_unlock(&p->platform_lock);
        }
        return OK;
    }
    if (next->deadline && next->ticks >= next->deadline) {
        if ((next->svr & 256) && !(next->lvt[0] & 65536))
            next->pending = next->lvt[0] & 255;
        if (next->lvt[0] & (1u << 17))
            next->deadline += (uint64_t)next->timer_initial * timer_scale(next);
        else
            next->deadline = 0;
    }
    if (next->hpet_enabled && !next->pending) {
        unsigned i = 0;
        uint64_t when = next_hpet(next, &i);
        if (when && next->ticks >= when) {
            unsigned irq = (next->hpet_mode[i] >> 9) & 31;
            if (next->hpet_legacy && i < 2) irq = i ? 8 : 2; // MADT IRQ 0 override
            if (next->hpet_mode[i] & 2) next->hpet_status |= 1u << i;
            if (irq >= 24) return (X86Step){ STEP_UNSUPPORTED, next->frame.rip, 0 };
            unsigned route = next->routes[irq*2];
            if (!(route & 65536)) {
                if ((route & 0x700) || next->routes[irq*2+1] || (route & 255) < 16)
                    return (X86Step){ STEP_UNSUPPORTED, next->frame.rip, 0 };
                next->pending = route & 255;
            }
            next->hpet_fired[i] = true;
        }
    }
    if (next->bus && next->bus->levels && !next->pending && !next->in_service) {
        uint32_t lines = next->bus->levels & 0xffffff;
        while (lines) {
            unsigned pin = __builtin_ctz(lines);
            uint32_t route = next->routes[2*pin];
            lines &= lines-1;
            if ((route & 0x10700) || next->routes[2*pin+1]) continue;
            if ((route & 255) >= 16 && (route & 255) > next->pending)
                next->pending = route & 255;
        }
    }
    return OK;
}

static unsigned smp_deliverable_vector(const X86System *next)
{
    X86SMPVCPU *v = &next->smp->vcpu[next->apic_id];
    if (__atomic_load_n(&v->nmi_pending, __ATOMIC_ACQUIRE)) return 2;
    if (next->shadow || !(next->frame.rflags & 512)) return 0;
    unsigned vec = x86_smp_highest_bit(v->irr);
    if (vec < 16) {
        vec = x86_smp_recheck_irq(v);
        if (vec < 16) return vec == 2 ? 2 : 0;
    }
    unsigned isr = x86_smp_highest_bit(next->lapic_isr);
    if ((vec >> 4) > ((next->tpr >> 4) & 15) && (vec >> 4) > (isr >> 4))
        return vec;
    return 0;
}

// Keep delivery separate from instruction execution. The caller counts
// successful hardware entries separately and never runs guest code twice.
bool x86_block_trap(X86System *s,X86Memory *mem,unsigned vector,uint64_t pc,
                    const X86Step *fault,bool software)
{
    X86System next=*s;
    next.shadow=false;
    Decode d={.mem=mem,.cpu=&next,.pc=pc,.scalar=true};
    if (interrupt(&d,vector,fault,software ? SOFTWARE : EXCEPTION).status) return false;
    next.frame.rip=d.pc;
    *s=next;
    return true;
}

int x86_block_events(X86System *s,X86Memory *mem)
{
    X86System next=*s;
    if (poll_events(&next).status) return -1;
    unsigned vec = 0;
    if (next.smp) {
        vec = smp_deliverable_vector(&next);
        if (vec == 2) __atomic_store_n(&next.smp->vcpu[next.apic_id].nmi_pending, 0u, __ATOMIC_RELEASE);
    } else if (!next.shadow && (next.frame.rflags&512) && !next.in_service &&
               (next.pending>>4)>((next.tpr>>4)&15)) {
        vec = next.pending;
    }
    if (vec) {
        Decode d={.mem=mem,.cpu=&next,.pc=next.frame.rip,.scalar=true};
        if (interrupt(&d,vec,NULL,EXTERNAL).status) return -1;
        next.frame.rip=d.pc;
    }
    *s=next;
    return vec != 0;
}

// The first few, for the log: an instruction missing here looks the same to
// the program as one its CPU never had.
static void report_refusal(X86Memory *mem, const X86System *s, unsigned vector)
{
    static unsigned reported;
    if (__atomic_fetch_add(&reported, 1u, __ATOMIC_RELAXED) >= 16) return;
    char bytes[15*3+1] = "";
    for (unsigned i = 0; i < 15; i++) {
        uint8_t byte;
        if (!x86_peek(mem, s->frame.rip + i, &byte, 1, true)) break;
        snprintf(bytes + 3*i, 4, " %02x", byte);
    }
    fprintf(stderr, "program exception %u rip=%#llx c64=%u bytes%s\n", vector,
            (unsigned long long)s->frame.rip, s->code64, bytes);
}

X86Step x86_system_step(X86Memory *mem, X86System *cpu)
{
    if (!cpu || !mem || !mem->ram || !mem->size || (mem->size & 4095))
        return (X86Step){ STEP_UNSUPPORTED, 0, 0 };
    x86_x87_sync(cpu);
    // The common scalar path can retry with just the architectural frame.
    // Timer boundaries, device access and system instructions use the full
    // transaction below. Do not retire any part of a failed instruction.
    if (!cpu->smp && !cpu->real_mode && cpu->code64 && (cpu->cr0 & PG) && !cpu->shadow && !cpu->monitor_armed &&
        !cpu->pending && (!cpu->bus || !cpu->bus->levels) &&
        (!cpu->deadline || cpu->ticks < cpu->deadline)) {
        unsigned timer=0;
        uint64_t wake=cpu->hpet_enabled ? next_hpet(cpu,&timer) : 0;
        if (!wake || cpu->ticks<wake) {
            X86Frame old=cpu->frame;
            Decode scalar={.mem=mem,.cpu=cpu,.pc=old.rip,.scalar=true};
            X86Step r=execute(&scalar);
            if (!r.status) {
                cpu->frame.rip=scalar.pc;
                cpu->ticks++;
                return OK;
            }
            cpu->frame=old;
            if (r.status!=STEP_REDISPATCH && r.status!=STEP_PAGE_FAULT && !user_mode(cpu)) return r;
        }
    }
    X86System next = *cpu;
    Decode d = { .mem = mem, .cpu = &next, .pc = next.frame.rip };
    TRY(poll_events(&next));
    unsigned ext_vec = 0;
    if (next.smp) {
        ext_vec = smp_deliverable_vector(&next);
        if (ext_vec == 2) __atomic_store_n(&next.smp->vcpu[next.apic_id].nmi_pending, 0u, __ATOMIC_RELEASE);
    } else if (!next.shadow && (next.frame.rflags & 512) && !next.in_service &&
               (next.pending >> 4) > ((next.tpr >> 4) & 15)) {
        ext_vec = next.pending;
    }
    if (ext_vec) {
        TRY(interrupt(&d, ext_vec, NULL, EXTERNAL));
    } else {
        next.shadow = false;
        X86Step step = execute(&d);
        bool refused = user_mode(cpu) && (step.status == STEP_UNSUPPORTED || step.status == STEP_NONCANONICAL);
        if ((refused || (step.status == STEP_PAGE_FAULT && (cpu->code64 || user_mode(cpu)))) && cpu->idt_limit >= 239) {
            // Restore restartable state while keeping this tick's timer event.
            uint64_t deadline = next.deadline;
            uint8_t pending = next.pending;
            unsigned status = next.hpet_status;
            bool fired[3];
            memcpy(fired, next.hpet_fired, sizeof(fired));
            next = *cpu;
            next.shadow = false;
            next.deadline = deadline;
            next.pending = pending;
            next.hpet_status = status;
            memcpy(next.hpet_fired, fired, sizeof(fired));
            d.pc = next.frame.rip;
            if (refused) {
                // A program's own mistake (or an instruction this CPU does
                // not have) ends that program, not the machine.
                X86Step original = step;
                bool protection = step.status == STEP_NONCANONICAL || d.fault == FAULT_PROTECTION;
                unsigned vector = protection ? 13 : d.fault == FAULT_DIVIDE ? 0 : 6;
                step.error = 0;
                report_refusal(mem, cpu, vector);
                if (interrupt(&d, vector, protection ? &step : NULL, EXCEPTION).status) return original;
            } else TRY(interrupt(&d, 14, &step, EXCEPTION));
        } else if (step.status) return step;
    }
    next.frame.rip = narrow(&d, d.pc);
    if (next.smp) next.ticks = x86_smp_now_ticks(next.smp);
    else next.ticks++; // Deterministic bootstrap clock, one tick per step.
    *cpu = next;
    return OK;
}
