// SPDX-License-Identifier: GPL-2.0-or-later
// Shared dual-vCPU SMP platform state: synchronized 2.0 GHz virtual clock,
// shared HPET/IOAPIC/PCI/PM/PIC, per-vCPU atomic LAPIC IRR + INIT/SIPI + wake.
#pragma once
#include <mach/mach_time.h>
#include <os/lock.h>
#include <sys/event.h>
#include <unistd.h>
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
    // A peer marked pages this vCPU may have writable: 1 when all of them are
    // in marked_pfns (pfn + 1), 2 when that was full. See x86_smp_marked.
    uint32_t write_tlb_flush_req;
    uint32_t marked_pfns[16];
    // Odd while the vCPU is inside a translated slice (see x86_smp_quiesce).
    uint32_t slice_seq;
    // The page (pfn + 1) this vCPU last announced a store to from inside a
    // slice. Until the slice ends the store may still be on its way.
    uint32_t storing_pfn;
    // A peer keeps being refused writes to this page (pfn + 1) because of
    // this vCPU's code or page-table mark on it. See dbt_reclaim_page.
    uint64_t reclaim_pfn;
    void *dbt;
    uint64_t monitored_line;
    uint32_t monitor_armed;
    // Diagnostics, written only by the owning vCPU thread (relaxed atomics).
    uint64_t steps, idle_ns, idle_sleeps, idle_spins;
    uint64_t sleeps_timed, sleep_late_ns, sleeps_late_half, sleeps_late_2ms, sleep_late_max; // profile builds
    uint64_t wait_deadline; // atomic: timer deadline while halted (0 = none)
    // Host counter at this vCPU's last visit to its dispatch loop, zero
    // while it is halted or parked (atomic). See x86_smp_beat.
    uint64_t beat_cnt;
    uint64_t hold_skip; // owner: peer beat a hold already gave up on
    // Diagnostics, owner thread only: stalls of 20 ms and more.
    uint64_t max_gap_cnt, gaps_20ms, gaps_100ms, gap_cnt;
    pthread_mutex_t wake_mu;
    pthread_cond_t wake_cv;
    int wake_kq; // idle sleeps and wakes (x86_smp_sleep), or -1: the condition variable
} X86SMPVCPU;

typedef struct X86SMP {
    unsigned ncpu;
    os_unfair_lock platform_lock;
    // Synchronized 2.0 GHz monotonic virtual clock across all vCPUs.
    uint64_t host_t0_cnt;
    uint64_t cnt_freq;
    uint64_t tsc_offset;
    // Idle warp: when every vCPU is halted, advance the clock to the next
    // timer or device deadline instead of sleeping (as the one-CPU clock does).
    os_unfair_lock warp_lock;
    bool warp;
    uint64_t boot_warp_until; // guest ticks, atomic, zero when startup is over
    // Ticks a vCPU keeps polling for a wake before it sleeps, while another
    // vCPU is running (PT_XNU_SMP_SPIN_US).
    uint64_t spin_ticks;
    // Stall guard (two processors): nonzero while one vCPU keeps the guest
    // clock still for a peer that is stuck in host code (atomic).
    uint64_t hold_cnt;
    os_unfair_lock stall_lock; // serializes vCPUs back from a stall
    uint64_t stall_grace_cnt, stall_limit_cnt; // 0 grace = guard off
    uint64_t holds, held_cnt, max_held_cnt, hold_timeouts; // written under the hold
    uint32_t disk_wait; // atomic: guest deadline depends on a host commit
    uint32_t disk_done; // atomic: that commit has ended, for a vCPU to report
    uint64_t device_next_ticks; // atomic: next device frame deadline (0 = none)
    uint64_t display_next_ticks; // atomic: the display's next vertical blank (0 = none)
    uint64_t warps, warped_ticks;
#ifdef PT_XNU_PROFILE
    uint64_t max_warp_ticks; // warp_lock
    uint64_t max_usb_late, usb_backlogs, max_service_wait; // platform_lock
#endif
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
    uint32_t power_off; // latched S5 from either CPU
    uint32_t reset; // latched platform reset request from either CPU
    uint8_t pic_mask[2];
    // Per-vCPU LAPIC destination IDs / LDRs (atomic for cross-vCPU IPI lookup).
    uint32_t ldr[X86_MAX_VCPUS];
    uint32_t dfr[X86_MAX_VCPUS];
    uint32_t svr[X86_MAX_VCPUS];
    // Shared code-page directory: bit v = vCPU v code on pfn; bit 4+v = leaf code-PT.
    uint8_t *code_pages;
    size_t code_pages_cap;
    void (*notify_code_write)(void *dbt, uint64_t pa, size_t len, bool before);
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
    smp->warp_lock = OS_UNFAIR_LOCK_INIT;
    smp->stall_lock = OS_UNFAIR_LOCK_INIT;
    const char *warp_env = getenv("PT_XNU_SMP_WARP");
    // Keep the platform clock on host time, including while every CPU is
    // asleep. Advancing to each timer deadline makes idle guest time race
    // live USB, network and power-management deadlines.
    smp->warp = warp_env && atoi(warp_env) != 0;
    const char *spin_env = getenv("PT_XNU_SMP_SPIN_US");
    smp->spin_ticks = (spin_env ? strtoull(spin_env, NULL, 10) : 0) * 2000u;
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
    smp->stall_grace_cnt = smp->cnt_freq / 50; // 20 ms
    smp->stall_limit_cnt = smp->cnt_freq;      // 1 s
    smp->code_pages_cap = ram_size >> 12;
    if (smp->code_pages_cap) {
        smp->code_pages = calloc(smp->code_pages_cap, 1);
        if (!smp->code_pages) return false;
    }
    for (unsigned i = 0; i < ncpu; i++) {
        smp->dfr[i] = 0xffffffffu;
        pthread_mutex_init(&smp->vcpu[i].wake_mu, NULL);
        pthread_cond_init(&smp->vcpu[i].wake_cv, NULL);
        int kq = kqueue();
        struct kevent64_s wake;
        EV_SET64(&wake, 0, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, 0, 0, 0);
        if (kq >= 0 && kevent64(kq, &wake, 1, NULL, 0, 0, NULL) < 0) { close(kq); kq = -1; }
        smp->vcpu[i].wake_kq = kq;
        smp->vcpu[i].ap_state = i == 0 ? X86_AP_RUNNING : X86_AP_WAIT_INIT;
    }
    return true;
}

static inline void x86_smp_destroy(X86SMP *smp)
{
    if (!smp) return;
    for (unsigned i = 0; i < smp->ncpu; i++) {
        if (smp->vcpu[i].wake_kq >= 0) close(smp->vcpu[i].wake_kq);
        pthread_cond_destroy(&smp->vcpu[i].wake_cv);
        pthread_mutex_destroy(&smp->vcpu[i].wake_mu);
    }
    free(smp->code_pages);
    smp->code_pages = NULL;
    smp->code_pages_cap = 0;
}

static inline uint64_t x86_smp_elapsed_ticks(uint64_t dt, uint64_t freq)
{
    if (freq == 1000000000ull) return dt << 1;
    // 24 MHz ARM counter to 2 GHz TSC. The constant divisor lets clang
    // use multiply-high instead of calling the 128-bit division helper.
    if (freq == 24000000ull && dt <= UINT64_MAX / 250) return dt * 250 / 3;
    return (uint64_t)(((__uint128_t)dt * 2000000000ull) / freq);
}

static inline uint64_t x86_smp_host_counter(void)
{
    uint64_t now = 0;
#if defined(__aarch64__)
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
#else
    now = mach_absolute_time();
#endif
    return now;
}

static inline uint64_t x86_smp_now_ticks(const X86SMP *smp)
{
    uint64_t now=x86_smp_host_counter();
    uint64_t t0 = __atomic_load_n(&smp->host_t0_cnt, __ATOMIC_RELAXED);
    uint64_t dt = now >= t0 ? now - t0 : 0;
    uint64_t off = __atomic_load_n(&smp->tsc_offset, __ATOMIC_RELAXED);
    return x86_smp_elapsed_ticks(dt,smp->cnt_freq) + off;
}

static inline unsigned x86_smp_highest_bit(const uint32_t bits[8])
{
    for (int i = 7; i >= 0; i--) {
        uint32_t w = __atomic_load_n(&bits[i], __ATOMIC_ACQUIRE);
        if (w) return (unsigned)(i * 32 + 31 - __builtin_clz(w));
    }
    return 0;
}

// The first IRR scan saw no interrupt. A peer may have queued an IPI and
// published pending_any since then. Acquire that publication before checking
// again. A later publisher sets the hint itself, so never clear it again here.
static inline unsigned x86_smp_recheck_irq(X86SMPVCPU *v)
{
    if (!__atomic_load_n(&v->pending_any, __ATOMIC_ACQUIRE)) return 0;
    __atomic_exchange_n(&v->pending_any, 0u, __ATOMIC_ACQ_REL);
    unsigned vector = x86_smp_highest_bit(v->irr);
    if (__atomic_load_n(&v->nmi_pending, __ATOMIC_ACQUIRE)) vector = 2;
    if (vector || __atomic_load_n(&v->code_flush_req, __ATOMIC_ACQUIRE))
        __atomic_store_n(&v->pending_any, 1u, __ATOMIC_RELEASE);
    return vector;
}

// End a vCPU's idle sleep. The queue remembers a wake that comes before the
// sleep; the condition variable needs wake_mu held for that.
static inline void x86_smp_signal(X86SMPVCPU *v)
{
    if (v->wake_kq >= 0) {
        struct kevent64_s wake;
        EV_SET64(&wake, 0, EVFILT_USER, 0, NOTE_TRIGGER, 0, 0, 0, 0);
        kevent64(v->wake_kq, &wake, 1, NULL, 0, 0, NULL);
    } else pthread_cond_signal(&v->wake_cv);
}

// Called with wake_mu held, which is free during the sleep. True when the time
// ran out. The system lets a thread's timeouts run late to save power, by half
// a millisecond for one of a millisecond; a critical timer is some 15 us late.
static inline bool x86_smp_sleep(X86SMPVCPU *v, uint64_t wait_ns)
{
    if (v->wake_kq >= 0) {
        struct kevent64_s timer, event;
        EV_SET64(&timer, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_NSECONDS | NOTE_CRITICAL, (int64_t)wait_ns, 0, 0, 0);
        pthread_mutex_unlock(&v->wake_mu);
        int n = kevent64(v->wake_kq, &timer, 1, &event, 1, 0, NULL);
        pthread_mutex_lock(&v->wake_mu);
        return n == 1 && event.filter == EVFILT_TIMER;
    }
    struct timeval tv;
    gettimeofday(&tv, NULL);
    uint64_t abs_ns = (uint64_t)tv.tv_sec * 1000000000ull + (uint64_t)tv.tv_usec * 1000ull + wait_ns;
    struct timespec ts = { .tv_sec = (time_t)(abs_ns / 1000000000ull),
                           .tv_nsec = (long)(abs_ns % 1000000000ull) };
    return pthread_cond_timedwait(&v->wake_cv, &v->wake_mu, &ts) != 0;
}

static inline void x86_smp_wake(X86SMP *smp, unsigned target)
{
    if (!smp || target >= smp->ncpu) return;
    X86SMPVCPU *v = &smp->vcpu[target];
    __atomic_store_n(&v->pending_any, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&v->halted, __ATOMIC_SEQ_CST)) {
        pthread_mutex_lock(&v->wake_mu);
        x86_smp_signal(v);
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

// Tell vCPU i that page pfn has been marked. The mark itself comes first.
static inline void x86_smp_marked(X86SMP *smp, unsigned i, uint64_t pfn)
{
    X86SMPVCPU *v = &smp->vcpu[i];
    uint32_t how = 2u;
    for (unsigned k = 0; k < 16; k++) {
        uint32_t none = 0;
        if (__atomic_compare_exchange_n(&v->marked_pfns[k], &none, (uint32_t)pfn + 1u, false,
                                        __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) { how = 1u; break; }
    }
    __atomic_fetch_or(&v->write_tlb_flush_req, how, __ATOMIC_SEQ_CST);
}

// True when the mark is new.
static inline bool x86_smp_mark_code_bits(X86SMP *smp, unsigned self, uint64_t pfn, uint8_t bit)
{
    if (!smp || pfn >= smp->code_pages_cap) return false;
    if (!(__atomic_load_n(&smp->code_pages[pfn], __ATOMIC_RELAXED) & bit)) {
        uint8_t prev = __atomic_fetch_or(&smp->code_pages[pfn], bit, __ATOMIC_SEQ_CST);
        if (!(prev & bit)) {
            for (unsigned i = 0; i < smp->ncpu; i++) {
                if (i != self) x86_smp_marked(smp, i, pfn);
            }
            return true;
        }
    }
    return false;
}

// A vCPU is about to sleep until something stores to this page (MONITOR).
// Any vCPU may have it writable from before, and such a store would pass
// unseen: the sleeper then only wakes when its time runs out. The mark stays,
// as the same few pages are monitored again and again, and its bit belongs to
// no vCPU, so that none takes the page for its peer's code.
enum { X86_PAGE_MONITORED = 0x04 };
_Static_assert(X86_MAX_VCPUS <= 2, "X86_PAGE_MONITORED is the code bit of a third vCPU");
static inline void x86_smp_mark_monitored(X86SMP *smp, uint64_t pfn)
{
    if (!smp || pfn >= smp->code_pages_cap ||
        (__atomic_load_n(&smp->code_pages[pfn], __ATOMIC_RELAXED) & X86_PAGE_MONITORED)) return;
    if (!(__atomic_fetch_or(&smp->code_pages[pfn], X86_PAGE_MONITORED, __ATOMIC_SEQ_CST) & X86_PAGE_MONITORED))
        for (unsigned i = 0; i < smp->ncpu; i++) x86_smp_marked(smp, i, pfn);
}

static inline bool x86_smp_mark_code_page(X86SMP *smp, unsigned self, uint64_t pfn)
{
    return x86_smp_mark_code_bits(smp, self, pfn, (uint8_t)(1u << self));
}

static inline bool x86_smp_mark_code_pt_page(X86SMP *smp, unsigned self, uint64_t pfn)
{
    return x86_smp_mark_code_bits(smp, self, pfn, (uint8_t)(16u << self));
}

// vCPU self's shadow page tables now depend on guest page-table page pfn.
// Peers stop caching it as writable and report every write to it.
static inline void x86_smp_mark_shadow_pt(X86SMP *smp, unsigned self, uint64_t pfn)
{
    if (!smp || pfn >= smp->code_pages_cap) return;
    uint8_t bit = (uint8_t)(16u << self);
    if (__atomic_load_n(&smp->code_pages[pfn], __ATOMIC_SEQ_CST) & bit) return;
    __atomic_fetch_or(&smp->code_pages[pfn], bit, __ATOMIC_SEQ_CST);
    for (unsigned i = 0; i < smp->ncpu; i++) {
        if (i != self) x86_smp_marked(smp, i, pfn);
    }
}

// Wait until every other vCPU has left the translated slice it was in when
// this was called. A slice announces a write before it stores, and holds
// writable translations only until its next entry, so afterwards no peer can
// store to a page marked before the call without announcing it. The caller
// must not be between an announcement and a store itself; it is counted as
// outside its slice while it waits, so two vCPUs cannot wait on each other.
static inline bool x86_smp_quiesce(X86SMP *smp, unsigned self)
{
    bool clean = true;
    uint32_t mine = __atomic_load_n(&smp->vcpu[self].slice_seq, __ATOMIC_RELAXED);
    if (mine & 1u) __atomic_store_n(&smp->vcpu[self].slice_seq, mine + 1u, __ATOMIC_SEQ_CST);
    for (unsigned i = 0; i < smp->ncpu; i++) {
        if (i == self) continue;
        uint32_t q = __atomic_load_n(&smp->vcpu[i].slice_seq, __ATOMIC_SEQ_CST);
        if (!(q & 1u)) continue;
        uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        while (__atomic_load_n(&smp->vcpu[i].slice_seq, __ATOMIC_SEQ_CST) == q) {
            if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0 > 20000000ull) { clean = false; break; }
#if defined(__aarch64__)
            __asm__ volatile("isb");
#endif
        }
    }
    if (mine & 1u) __atomic_store_n(&smp->vcpu[self].slice_seq, mine + 2u, __ATOMIC_SEQ_CST);
    return clean;
}

// With before, the caller has not stored yet: what memory holds is what a peer
// may have used, and it learns from that how little it has to drop.
static inline void x86_smp_announce(X86SMP *smp, unsigned self, uint64_t pa, size_t len, bool before)
{
    if (!smp || !len) return;
    uint64_t pfn = pa >> 12;
    if (pfn >= smp->code_pages_cap) return;
    // The store, or with before the note that one is coming (storing_pfn),
    // before the look at who marked the page. Who marks it looks at those after.
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint8_t mask = __atomic_load_n(&smp->code_pages[pfn], __ATOMIC_ACQUIRE);
    uint8_t others = (uint8_t)(((mask | (mask >> 4)) & 0x0fu) & ~(1u << self));
    if (!others) return;
    void (*fn)(void *, uint64_t, size_t, bool) = __atomic_load_n(&smp->notify_code_write, __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < smp->ncpu; i++) {
        if (others & (1u << i)) {
            void *peer = __atomic_load_n(&smp->vcpu[i].dbt, __ATOMIC_ACQUIRE);
            if (fn && peer) {
                fn(peer, pa, len, before);
            } else {
                __atomic_store_n(&smp->vcpu[i].code_flush_req, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&smp->vcpu[i].pending_any, 1u, __ATOMIC_RELEASE);
            }
        }
    }
}

static inline void x86_smp_notify_write(X86SMP *smp, unsigned self, uint64_t pa, size_t len)
{
    x86_smp_announce(smp, self, pa, len, false);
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
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (uint64_t pfn = start; pfn <= end; pfn++) {
        uint8_t m = __atomic_load_n(&smp->code_pages[pfn], __ATOMIC_ACQUIRE);
        dirty |= (uint8_t)((m | (m >> 4)) & 0x0fu);
    }
    if (!dirty) return;
    void (*fn)(void *, uint64_t, size_t, bool) = __atomic_load_n(&smp->notify_code_write, __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < smp->ncpu; i++) {
        if (dirty & (1u << i)) {
            void *peer = __atomic_load_n(&smp->vcpu[i].dbt, __ATOMIC_ACQUIRE);
            if (fn && peer) {
                fn(peer, pa, len, false);
            } else {
                __atomic_store_n(&smp->vcpu[i].code_flush_req, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&smp->vcpu[i].pending_any, 1u, __ATOMIC_RELEASE);
            }
        }
    }
}

static inline bool x86_smp_can_warp(const X86SMP *smp)
{
    return smp->warp || __atomic_load_n(&smp->boot_warp_until,__ATOMIC_ACQUIRE);
}

static inline void x86_smp_finish_boot_warp(X86SMP *smp)
{
    if (!__atomic_load_n(&smp->boot_warp_until,__ATOMIC_ACQUIRE)) return;
    os_unfair_lock_lock(&smp->warp_lock);
    __atomic_store_n(&smp->boot_warp_until,0,__ATOMIC_RELEASE);
    os_unfair_lock_unlock(&smp->warp_lock);
}

// Called by a halted vCPU holding its wake mutex with a timer deadline.
// Returns true when the wait is over without sleeping.
static inline bool x86_smp_try_warp(X86SMP *smp, unsigned self, uint64_t deadline_ticks)
{
    bool done = false;
    os_unfair_lock_lock(&smp->warp_lock);
    uint64_t target = deadline_ticks;
    // Recheck under the lock. A device service may have ended the boot
    // window since we published our deadline. Never jump past its end.
    if (!smp->warp) {
        uint64_t until=__atomic_load_n(&smp->boot_warp_until,__ATOMIC_RELAXED);
        if (!until || x86_smp_now_ticks(smp)>=until) {
            __atomic_store_n(&smp->boot_warp_until,0,__ATOMIC_RELEASE);
            os_unfair_lock_unlock(&smp->warp_lock);
            return false;
        }
        if (target>until) target=until;
    }
    bool all_idle = true;
    for (unsigned c = 0; c < smp->ncpu && all_idle; c++) {
        if (c == self) continue;
        X86SMPVCPU *o = &smp->vcpu[c];
        if (c && __atomic_load_n(&o->ap_state, __ATOMIC_ACQUIRE) != X86_AP_RUNNING) {
            // A parked AP only leaves on INIT/SIPI from a running vCPU.
            if (__atomic_load_n(&o->ap_state, __ATOMIC_ACQUIRE) == X86_AP_START_SIPI) all_idle = false;
            continue;
        }
        if (!__atomic_load_n(&o->halted, __ATOMIC_SEQ_CST) || x86_smp_highest_bit(o->irr) ||
            __atomic_load_n(&o->nmi_pending, __ATOMIC_ACQUIRE)) {
            all_idle = false;
            break;
        }
        uint64_t d = __atomic_load_n(&o->wait_deadline, __ATOMIC_ACQUIRE);
        if (d && d < target) target = d;
    }
    if (all_idle && !__atomic_load_n(&smp->disk_wait,__ATOMIC_ACQUIRE)) {
        uint64_t dev = __atomic_load_n(&smp->device_next_ticks, __ATOMIC_ACQUIRE);
        if (dev && dev < target) target = dev;
        uint64_t now = x86_smp_now_ticks(smp);
        if (target > now) {
            __atomic_fetch_add(&smp->tsc_offset, target - now, __ATOMIC_ACQ_REL);
#ifdef PT_XNU_PROFILE
            if (target-now>smp->max_warp_ticks) smp->max_warp_ticks=target-now;
#endif
            smp->warps++;
            smp->warped_ticks += target - now;
        }
        done = true;
        for (unsigned c = 0; c < smp->ncpu; c++) {
            if (c == self) continue;
            X86SMPVCPU *o = &smp->vcpu[c];
            uint64_t d = __atomic_load_n(&o->wait_deadline, __ATOMIC_ACQUIRE);
            // A missed signal costs at most the 1 ms wait cap.
            if (d && d <= target) x86_smp_signal(o);
        }
    }
    os_unfair_lock_unlock(&smp->warp_lock);
    return done;
}

// Called under wake_mu. A peer that sees halted must also see the timer
// bound, including before this CPU enters try_warp. Zero means unbounded.
static inline void x86_smp_publish_wait(X86SMPVCPU *v, uint64_t deadline_ticks)
{
    __atomic_store_n(&v->wait_deadline, deadline_ticks, __ATOMIC_RELEASE);
    __atomic_store_n(&v->halted, 1u, __ATOMIC_SEQ_CST);
}

static inline void x86_smp_end_wait(X86SMP *smp, X86SMPVCPU *v)
{
    // A warp already reading halted must finish before we retire the
    // deadline or execute guest instructions. The warp never takes wake_mu.
    bool sync=x86_smp_can_warp(smp);
    if (sync) os_unfair_lock_lock(&smp->warp_lock);
    __atomic_store_n(&v->halted, 0u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&v->wait_deadline, 0, __ATOMIC_RELEASE);
    if (sync) os_unfair_lock_unlock(&smp->warp_lock);
}

// Stall guard. The guest clock follows the host's, so a vCPU thread that is
// stuck in host code (a long device operation, a lock, a page-in) looks to
// its peer like a processor that ignores interrupts. Snow Leopard panics
// after a quarter of a second of that ("pmap_flush_tlbs() timeout",
// "Spinlock acquisition timed out"). Every vCPU calls this at the top of its
// dispatch loop and again before each translated slice: checkpoints where it
// executes no guest code and holds no device lock. A vCPU that has not
// passed one for the grace time, and is not inside a slice, is away: it has
// seen nothing of the guest clock since. A vCPU that finds its peer away
// stops here until the peer is back and then removes from the clock the time
// neither of them ran, including what passed before it arrived if it was
// away itself (the usual case: one works under the platform lock, the other
// queues for it). Neither executes guest code while the clock base moves:
// the returning peer waits below for the hold to end. A vCPU about to halt
// passes guard false: it only waits out a hold, it does not start one.
static inline bool x86_smp_away(const X86SMPVCPU *v, const X86SMPVCPU *o, uint64_t beat, uint64_t now, uint64_t grace)
{
    return beat && now >= beat && now - beat >= grace && beat != v->hold_skip &&
        !(__atomic_load_n(&o->slice_seq, __ATOMIC_ACQUIRE) & 1);
}

// The peer holds the clock for this vCPU. Let it finish moving the base.
static inline void x86_smp_held(X86SMP *smp, X86SMPVCPU *v)
{
    while (__atomic_load_n(&smp->hold_cnt, __ATOMIC_SEQ_CST) && !__atomic_load_n(&smp->stop, __ATOMIC_ACQUIRE)) {
#if defined(__aarch64__)
        __asm__ volatile("yield");
#endif
    }
    __atomic_store_n(&v->beat_cnt, x86_smp_host_counter(), __ATOMIC_SEQ_CST);
}

static inline void x86_smp_beat(X86SMP *smp, unsigned self, bool guard)
{
    X86SMPVCPU *v = &smp->vcpu[self];
    uint64_t now = x86_smp_host_counter();
    uint64_t last = __atomic_load_n(&v->beat_cnt, __ATOMIC_RELAXED), gap = last ? now - last : 0;
    if (gap >= smp->cnt_freq / 50) {
        v->gaps_20ms++;
        v->gap_cnt += gap;
        if (gap >= smp->cnt_freq / 10) v->gaps_100ms++;
        if (gap > v->max_gap_cnt) v->max_gap_cnt = gap;
    }
    uint64_t grace = smp->stall_grace_cnt;
    if (smp->ncpu != 2 || !grace) {
        __atomic_store_n(&v->beat_cnt, now, __ATOMIC_SEQ_CST);
        return;
    }
    X86SMPVCPU *o = &smp->vcpu[!self];
    uint64_t stale = __atomic_load_n(&o->beat_cnt, __ATOMIC_SEQ_CST);
    bool away = guard && x86_smp_away(v, o, stale, now, grace);
    if (gap <= grace && !away) {
        // The usual case. Publish, then look for a hold: its owner looks
        // for this beat after raising it, so one of the two sees the other.
        __atomic_store_n(&v->beat_cnt, now, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&smp->hold_cnt, __ATOMIC_SEQ_CST)) x86_smp_held(smp, v);
        return;
    }
    // Back from a stall, or the peer is in one. Both may arrive together.
    os_unfair_lock_lock(&smp->stall_lock);
    if (__atomic_load_n(&smp->hold_cnt, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&v->beat_cnt, now, __ATOMIC_SEQ_CST);
        os_unfair_lock_unlock(&smp->stall_lock);
        x86_smp_held(smp, v);
        return;
    }
    stale = __atomic_load_n(&o->beat_cnt, __ATOMIC_SEQ_CST);
    away = guard && x86_smp_away(v, o, stale, now, grace);
    if (away) {
        __atomic_store_n(&smp->hold_cnt, now | 1, __ATOMIC_SEQ_CST);
        // The peer passed a checkpoint just now: it may be in guest code.
        if (__atomic_load_n(&o->beat_cnt, __ATOMIC_SEQ_CST) != stale) {
            __atomic_store_n(&smp->hold_cnt, 0, __ATOMIC_SEQ_CST);
            away = false;
        }
    }
    if (!away) {
        __atomic_store_n(&v->beat_cnt, now, __ATOMIC_SEQ_CST);
        os_unfair_lock_unlock(&smp->stall_lock);
        return;
    }
    os_unfair_lock_unlock(&smp->stall_lock);
    // Neither has run since the later of the two went away.
    uint64_t mine = gap > grace ? last + grace : now, from = stale + grace > mine ? stale + grace : mine;
    if (from > now) from = now;
    bool expired = false;
    struct timespec nap = { 0, 100000 };
    for (;;) {
        if (__atomic_load_n(&o->beat_cnt, __ATOMIC_SEQ_CST) != stale ||
            __atomic_load_n(&smp->stop, __ATOMIC_ACQUIRE)) break;
        // The peer may be waiting for this vCPU to act: never hold for long,
        // nor twice for one stall.
        if (x86_smp_host_counter() - now >= smp->stall_limit_cnt) { expired = true; break; }
        nanosleep(&nap, NULL);
    }
    uint64_t end = x86_smp_host_counter(), held = end - from;
    __atomic_fetch_add(&smp->host_t0_cnt, held, __ATOMIC_SEQ_CST);
    smp->holds++;
    smp->held_cnt += held;
    if (held > smp->max_held_cnt) smp->max_held_cnt = held;
    if (expired) { smp->hold_timeouts++; v->hold_skip = stale; }
    __atomic_store_n(&v->beat_cnt, end, __ATOMIC_SEQ_CST);
    __atomic_store_n(&smp->hold_cnt, 0, __ATOMIC_SEQ_CST);
}

static inline void x86_smp_wait(X86SMP *smp, unsigned self, uint64_t deadline_ticks, bool check_monitor)
{
    X86SMPVCPU *v = &smp->vcpu[self];
    x86_smp_beat(smp, self, false);
    __atomic_store_n(&v->beat_cnt, 0, __ATOMIC_SEQ_CST); // a halted processor is not stalled
    uint64_t now = x86_smp_now_ticks(smp);
    uint64_t wait_ns = 1000000u; // 1 ms cap so external PCI/USB IRQs stay crisp
    if (deadline_ticks) {
        if (deadline_ticks <= now) {
            __atomic_store_n(&v->idle_spins, v->idle_spins + 1, __ATOMIC_RELAXED);
            return;
        }
        uint64_t delta_ns = (deadline_ticks - now) / 2u;
        if (delta_ns < wait_ns) wait_ns = delta_ns;
    }
    // Wake for the display's vertical blank on time: with the 1 ms cap alone
    // the interrupt came up to a millisecond late, and the guest times its
    // frames from it.
    uint64_t display = __atomic_load_n(&smp->display_next_ticks, __ATOMIC_ACQUIRE);
    if (display > now && (display - now) / 2u < wait_ns) wait_ns = (display - now) / 2u;
    if (wait_ns < 5000u) { // <5 us: don't pay condvar overhead
        __atomic_store_n(&v->idle_spins, v->idle_spins + 1, __ATOMIC_RELAXED);
        return;
    }
    if (smp->spin_ticks) {
        // A sleeping host thread takes tens of microseconds to resume. While
        // a peer is running the wake usually comes from it and soon, so poll
        // first. With every peer halted, go straight to the warp below.
        bool peer_running = false;
        for (unsigned c = 0; c < smp->ncpu; c++) {
            if (c == self) continue;
            X86SMPVCPU *o = &smp->vcpu[c];
            if ((!c || __atomic_load_n(&o->ap_state, __ATOMIC_ACQUIRE) == X86_AP_RUNNING) &&
                !__atomic_load_n(&o->halted, __ATOMIC_SEQ_CST)) peer_running = true;
        }
        if (peer_running) {
            uint64_t spin_end = now + smp->spin_ticks;
            if (deadline_ticks && deadline_ticks < spin_end) spin_end = deadline_ticks;
            for (;;) {
                if (__atomic_load_n(&smp->stop, __ATOMIC_ACQUIRE) || x86_smp_highest_bit(v->irr) ||
                    __atomic_load_n(&v->nmi_pending, __ATOMIC_ACQUIRE) ||
                    (check_monitor && !__atomic_load_n(&v->monitor_armed, __ATOMIC_ACQUIRE))) {
                    uint64_t t = x86_smp_now_ticks(smp);
                    __atomic_store_n(&v->idle_ns, v->idle_ns + (t > now ? (t - now) / 2u : 0), __ATOMIC_RELAXED);
                    __atomic_store_n(&v->idle_spins, v->idle_spins + 1, __ATOMIC_RELAXED);
                    return;
                }
                if (x86_smp_now_ticks(smp) >= spin_end) break;
#if defined(__aarch64__)
                __asm__ volatile("yield");
#endif
            }
            if (deadline_ticks && deadline_ticks <= spin_end) {
                __atomic_store_n(&v->idle_spins, v->idle_spins + 1, __ATOMIC_RELAXED);
                return;
            }
        }
    }
    pthread_mutex_lock(&v->wake_mu);
    x86_smp_publish_wait(v, deadline_ticks);
    bool woke = __atomic_load_n(&smp->stop, __ATOMIC_ACQUIRE) != 0 ||
                x86_smp_highest_bit(v->irr) != 0 ||
                __atomic_load_n(&v->nmi_pending, __ATOMIC_ACQUIRE) != 0 ||
                (check_monitor && !__atomic_load_n(&v->monitor_armed, __ATOMIC_ACQUIRE));
    bool warped = false;
    if (!woke && x86_smp_can_warp(smp) && deadline_ticks) {
        warped = woke = x86_smp_try_warp(smp, self, deadline_ticks);
    }
    if (!woke) {
#ifdef PT_XNU_PROFILE
        uint64_t slept_from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        bool timed = x86_smp_sleep(v, wait_ns);
        uint64_t slept = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - slept_from;
        if (timed && slept > wait_ns) {
            // A wait that ran out: how far past the time asked for.
            uint64_t late = slept - wait_ns;
            v->sleeps_timed++;
            v->sleep_late_ns += late;
            if (late >= 500000) v->sleeps_late_half++;
            if (late >= 2000000) v->sleeps_late_2ms++;
            if (late > v->sleep_late_max) v->sleep_late_max = late;
        }
#else
        x86_smp_sleep(v, wait_ns);
#endif
    }
    x86_smp_end_wait(smp, v);
    pthread_mutex_unlock(&v->wake_mu);
    if (warped) return;
    uint64_t after = x86_smp_now_ticks(smp);
    __atomic_store_n(&v->idle_ns, v->idle_ns + (after > now ? (after - now) / 2u : 0), __ATOMIC_RELAXED);
    __atomic_store_n(&v->idle_sleeps, v->idle_sleeps + 1, __ATOMIC_RELAXED);
}
