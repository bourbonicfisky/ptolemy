// SPDX-License-Identifier: GPL-2.0-or-later
// Shared dual-vCPU SMP platform state: synchronized 2.0 GHz virtual clock,
// shared HPET/IOAPIC/PCI/PM/PIC, per-vCPU atomic LAPIC IRR + INIT/SIPI + wake.
#pragma once
#include <mach/mach_time.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

enum {
    X86_MAX_VCPUS     = 2,
    X86_AP_RUNNING    = 0,
    X86_AP_WAIT_INIT  = 1,
    X86_AP_WAIT_SIPI  = 2,
    X86_AP_START_SIPI = 3
};

typedef struct {
    _Alignas(64) uint32_t irr[8];
    uint32_t isr[8];
    uint32_t pending_any;
    uint32_t nmi_pending;
    uint32_t ap_state;
    uint32_t sipi_vector;
    uint32_t halted;
    uint32_t code_flush_req;
    uint32_t write_tlb_flush_req;
    void *dbt;
    uint64_t monitored_line;
    uint32_t monitor_armed;
    pthread_mutex_t wake_mu;
    pthread_cond_t wake_cv;
} X86SMPVCPU;

typedef struct X86SMP {
    unsigned ncpu;
    os_unfair_lock platform_lock;
    // Synchronized 2.0 GHz monotonic virtual clock across all vCPUs.
    uint64_t host_t0_cnt;
    uint64_t cnt_freq;
    uint64_t tsc_offset;
    // Shared platform devices (protected by platform_lock).
    uint32_t io_select, io_id, routes[48];
    uint64_t hpet_count, hpet_epoch, hpet_match[3];
    uint64_t hpet_next_ticks; // atomic cached next HPET deadline (0 = none)
    uint64_t last_service_ticks; // atomic last snow_usb_tick timestamp
    uint32_t hpet_mode[3], hpet_status;
    unsigned hpet_accesses;
    bool hpet_enabled, hpet_legacy, hpet_fired[3];
    uint32_t pci_address;
    uint16_t pm_enable, pm_control;
    uint8_t pic_mask[2];
    // Per-vCPU LAPIC destination IDs / LDRs (atomic for cross-vCPU IPI lookup).
    uint32_t ldr[X86_MAX_VCPUS];
    uint32_t dfr[X86_MAX_VCPUS];
    uint32_t svr[X86_MAX_VCPUS];
    // Shared code-page directory: bit v = vCPU v code on pfn; bit 4+v = leaf code-PT.
    uint8_t *code_pages;
    size_t code_pages_cap;
    void (*notify_code_write)(void *dbt, uint64_t pa, size_t len);
    // Global stop flag (panic / shutdown / exit).
    uint32_t stop;
    int stop_code;
    X86SMPVCPU vcpu[X86_MAX_VCPUS];
} X86SMP;

static inline bool x86_smp_init(X86SMP *smp, unsigned ncpu, size_t ram_size)
{
    memset(smp, 0, sizeof *smp);
    if (ncpu < 1 || ncpu > X86_MAX_VCPUS) return false;
    smp->ncpu = ncpu;
    smp->platform_lock = OS_UNFAIR_LOCK_INIT;
    uint64_t cnt = 0, frq = 0;
#if defined(__aarch64__)
    __asm__ volatile("mrs %0, cntfrq_el0\n\tmrs %1, cntvct_el0" : "=r"(frq), "=r"(cnt));
#endif
    if (!frq) {
        mach_timebase_info_data_t tb = { 1, 1 };
        mach_timebase_info(&tb);
        frq = tb.numer ? (1000000000ull * (uint64_t)tb.denom) / (uint64_t)tb.numer : 1000000000ull;
        cnt = mach_absolute_time();
    }
    smp->cnt_freq = frq;
    smp->host_t0_cnt = cnt;
    smp->tsc_offset = 0;
    smp->code_pages_cap = ram_size >> 12;
    if (smp->code_pages_cap) {
        smp->code_pages = calloc(smp->code_pages_cap, 1);
        if (!smp->code_pages) return false;
    }
    for (unsigned i = 0; i < ncpu; i++) {
        smp->dfr[i] = 0xffffffffu;
        pthread_mutex_init(&smp->vcpu[i].wake_mu, NULL);
        pthread_cond_init(&smp->vcpu[i].wake_cv, NULL);
        smp->vcpu[i].ap_state = i == 0 ? X86_AP_RUNNING : X86_AP_WAIT_INIT;
    }
    return true;
}

static inline void x86_smp_destroy(X86SMP *smp)
{
    if (!smp) return;
    for (unsigned i = 0; i < smp->ncpu; i++) {
        pthread_cond_destroy(&smp->vcpu[i].wake_cv);
        pthread_mutex_destroy(&smp->vcpu[i].wake_mu);
    }
    free(smp->code_pages);
    smp->code_pages = NULL;
    smp->code_pages_cap = 0;
}

static inline uint64_t x86_smp_now_ticks(const X86SMP *smp)
{
    uint64_t now = 0;
#if defined(__aarch64__)
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
#else
    now = mach_absolute_time();
#endif
    uint64_t dt = now >= smp->host_t0_cnt ? now - smp->host_t0_cnt : 0;
    uint64_t off = __atomic_load_n(&smp->tsc_offset, __ATOMIC_RELAXED);
    if (smp->cnt_freq == 1000000000ull) return (dt << 1) + off;
    return (uint64_t)(((__uint128_t)dt * 2000000000ull) / smp->cnt_freq) + off;
}

static inline unsigned x86_smp_highest_bit(const uint32_t bits[8])
{
    for (int i = 7; i >= 0; i--) {
        uint32_t w = __atomic_load_n(&bits[i], __ATOMIC_ACQUIRE);
        if (w) return (unsigned)(i * 32 + 31 - __builtin_clz(w));
    }
    return 0;
}

static inline void x86_smp_wake(X86SMP *smp, unsigned target)
{
    if (!smp || target >= smp->ncpu) return;
    X86SMPVCPU *v = &smp->vcpu[target];
    __atomic_store_n(&v->pending_any, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&v->halted, __ATOMIC_SEQ_CST)) {
        pthread_mutex_lock(&v->wake_mu);
        pthread_cond_signal(&v->wake_cv);
        pthread_mutex_unlock(&v->wake_mu);
    }
}

static inline void x86_smp_wake_all(X86SMP *smp)
{
    if (!smp) return;
    for (unsigned i = 0; i < smp->ncpu; i++) x86_smp_wake(smp, i);
}

static inline void x86_smp_raise_irq(X86SMP *smp, unsigned target, uint8_t vector)
{
    if (!smp || target >= smp->ncpu || vector < 16) return;
    X86SMPVCPU *v = &smp->vcpu[target];
    __atomic_fetch_or(&v->irr[vector >> 5], 1u << (vector & 31), __ATOMIC_ACQ_REL);
    x86_smp_wake(smp, target);
}

static inline void x86_smp_raise_nmi(X86SMP *smp, unsigned target)
{
    if (!smp || target >= smp->ncpu) return;
    X86SMPVCPU *v = &smp->vcpu[target];
    __atomic_store_n(&v->nmi_pending, 1u, __ATOMIC_RELEASE);
    x86_smp_wake(smp, target);
}

static inline void x86_smp_send_init(X86SMP *smp, unsigned target)
{
    if (!smp || target == 0 || target >= smp->ncpu) return;
    X86SMPVCPU *v = &smp->vcpu[target];
    __atomic_store_n(&v->ap_state, X86_AP_WAIT_SIPI, __ATOMIC_RELEASE);
    x86_smp_wake(smp, target);
}

static inline void x86_smp_send_sipi(X86SMP *smp, unsigned target, uint8_t vector)
{
    if (!smp || target == 0 || target >= smp->ncpu) return;
    X86SMPVCPU *v = &smp->vcpu[target];
    uint32_t expected = X86_AP_WAIT_SIPI;
    __atomic_store_n(&v->sipi_vector, vector, __ATOMIC_RELEASE);
    if (__atomic_compare_exchange_n(&v->ap_state, &expected, X86_AP_START_SIPI,
                                    false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        x86_smp_wake(smp, target);
}

static inline void x86_smp_snoop(X86SMP *smp, uint64_t physical, unsigned bytes)
{
    if (!smp) return;
    for (unsigned i = 0; i < smp->ncpu; i++) {
        X86SMPVCPU *v = &smp->vcpu[i];
        if (!__atomic_load_n(&v->monitor_armed, __ATOMIC_ACQUIRE)) continue;
        uint64_t line = __atomic_load_n(&v->monitored_line, __ATOMIC_RELAXED);
        if (physical < line + 64 && physical + bytes > line) {
            __atomic_store_n(&v->monitor_armed, 0u, __ATOMIC_RELEASE);
            x86_smp_wake(smp, i);
        }
    }
}

static inline void x86_smp_mark_code_bits(X86SMP *smp, unsigned self, uint64_t pfn, uint8_t bit)
{
    if (!smp || pfn >= smp->code_pages_cap) return;
    if (!(__atomic_load_n(&smp->code_pages[pfn], __ATOMIC_RELAXED) & bit)) {
        uint8_t prev = __atomic_fetch_or(&smp->code_pages[pfn], bit, __ATOMIC_ACQ_REL);
        if (!(prev & bit)) {
            for (unsigned i = 0; i < smp->ncpu; i++) {
                if (i != self)
                    __atomic_store_n(&smp->vcpu[i].write_tlb_flush_req, 1u, __ATOMIC_RELEASE);
            }
        }
    }
}

static inline void x86_smp_mark_code_page(X86SMP *smp, unsigned self, uint64_t pfn)
{
    x86_smp_mark_code_bits(smp, self, pfn, (uint8_t)(1u << self));
}

static inline void x86_smp_mark_code_pt_page(X86SMP *smp, unsigned self, uint64_t pfn)
{
    x86_smp_mark_code_bits(smp, self, pfn, (uint8_t)(16u << self));
}

static inline void x86_smp_notify_write(X86SMP *smp, unsigned self, uint64_t pa, size_t len)
{
    if (!smp || !len) return;
    uint64_t pfn = pa >> 12;
    if (pfn >= smp->code_pages_cap) return;
    uint8_t mask = __atomic_load_n(&smp->code_pages[pfn], __ATOMIC_ACQUIRE);
    uint8_t others = (uint8_t)(((mask | (mask >> 4)) & 0x0fu) & ~(1u << self));
    if (!others) return;
    void (*fn)(void *, uint64_t, size_t) = __atomic_load_n(&smp->notify_code_write, __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < smp->ncpu; i++) {
        if (others & (1u << i)) {
            void *peer = __atomic_load_n(&smp->vcpu[i].dbt, __ATOMIC_ACQUIRE);
            if (fn && peer) {
                fn(peer, pa, len);
            } else {
                __atomic_store_n(&smp->vcpu[i].code_flush_req, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&smp->vcpu[i].pending_any, 1u, __ATOMIC_RELEASE);
            }
        }
    }
}

static inline void x86_smp_notify_write_pfn(X86SMP *smp, unsigned self, uint64_t pfn)
{
    x86_smp_notify_write(smp, self, pfn << 12, 4096);
}

static inline void x86_smp_notify_dma(X86SMP *smp, uint64_t pa, size_t len)
{
    if (!smp || !len) return;
    uint64_t start = pa >> 12, end = (pa + len - 1) >> 12;
    if (end >= smp->code_pages_cap) end = smp->code_pages_cap - 1;
    uint8_t dirty = 0;
    for (uint64_t pfn = start; pfn <= end; pfn++) {
        uint8_t m = __atomic_load_n(&smp->code_pages[pfn], __ATOMIC_ACQUIRE);
        dirty |= (uint8_t)((m | (m >> 4)) & 0x0fu);
    }
    if (!dirty) return;
    void (*fn)(void *, uint64_t, size_t) = __atomic_load_n(&smp->notify_code_write, __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < smp->ncpu; i++) {
        if (dirty & (1u << i)) {
            void *peer = __atomic_load_n(&smp->vcpu[i].dbt, __ATOMIC_ACQUIRE);
            if (fn && peer) {
                fn(peer, pa, len);
            } else {
                __atomic_store_n(&smp->vcpu[i].code_flush_req, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&smp->vcpu[i].pending_any, 1u, __ATOMIC_RELEASE);
            }
        }
    }
}

static inline void x86_smp_wait(X86SMP *smp, unsigned self, uint64_t deadline_ticks, bool check_monitor)
{
    X86SMPVCPU *v = &smp->vcpu[self];
    uint64_t now = x86_smp_now_ticks(smp);
    uint64_t wait_ns = 1000000u; // 1 ms cap so external PCI/USB IRQs stay crisp
    if (deadline_ticks) {
        if (deadline_ticks <= now) return;
        uint64_t delta_ns = (deadline_ticks - now) / 2u;
        if (delta_ns < wait_ns) wait_ns = delta_ns;
    }
    if (wait_ns < 5000u) return; // <5 us: don't pay condvar overhead
    pthread_mutex_lock(&v->wake_mu);
    __atomic_store_n(&v->halted, 1u, __ATOMIC_SEQ_CST);
    bool woke = __atomic_load_n(&smp->stop, __ATOMIC_ACQUIRE) != 0 ||
                x86_smp_highest_bit(v->irr) != 0 ||
                __atomic_load_n(&v->nmi_pending, __ATOMIC_ACQUIRE) != 0 ||
                (check_monitor && !__atomic_load_n(&v->monitor_armed, __ATOMIC_ACQUIRE));
    if (!woke) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        uint64_t abs_ns = (uint64_t)tv.tv_sec * 1000000000ull + (uint64_t)tv.tv_usec * 1000ull + wait_ns;
        struct timespec ts = { .tv_sec = (time_t)(abs_ns / 1000000000ull),
                               .tv_nsec = (long)(abs_ns % 1000000000ull) };
        pthread_cond_timedwait(&v->wake_cv, &v->wake_mu, &ts);
    }
    __atomic_store_n(&v->halted, 0u, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&v->wake_mu);
}
