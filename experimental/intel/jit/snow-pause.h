// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "x86-smp.h"
#include <stdatomic.h>
#include <unistd.h>

// Only park at dispatch boundaries, outside device and translation locks.
// The last CPU in and first CPU out delimit the frozen clock interval.
static struct {
    pthread_mutex_t mutex;
    pthread_cond_t resume;
    atomic_bool requested;
    bool stopped;
    bool user, sleep; // who asked; the machine runs when neither does
    unsigned parked, cpus;
    uint64_t start;
} pauseGate={.mutex=PTHREAD_MUTEX_INITIALIZER,.resume=PTHREAD_COND_INITIALIZER};

static void snow_pause_update(bool *who, bool pause)
{
    pthread_mutex_lock(&pauseGate.mutex);
    *who=pause;
    bool any=(pauseGate.user || pauseGate.sleep) && !pauseGate.stopped;
    atomic_store(&pauseGate.requested,any);
    if (!any) pthread_cond_broadcast(&pauseGate.resume);
    pthread_mutex_unlock(&pauseGate.mutex);
}

static void snow_pause_set(bool pause) { snow_pause_update(&pauseGate.user,pause); }

// The Mac goes to sleep or has woken. Asleep and half awake it runs the
// processors for seconds at a time but not the graphics, and a guest processor
// that waits for those makes the guest's kernel panic. Returns once every
// processor is parked, or after a second.
static void snow_pause_sleep(bool asleep)
{
    snow_pause_update(&pauseGate.sleep,asleep);
    for (unsigned i=0;asleep && i<1000;i++) {
        pthread_mutex_lock(&pauseGate.mutex);
        bool done=pauseGate.stopped || (pauseGate.parked && pauseGate.parked==pauseGate.cpus);
        pthread_mutex_unlock(&pauseGate.mutex);
        if (done) return;
        usleep(1000);
    }
}

static void snow_pause_stop(void)
{
    pthread_mutex_lock(&pauseGate.mutex);
    pauseGate.stopped=true;
    atomic_store(&pauseGate.requested,false);
    pthread_cond_broadcast(&pauseGate.resume);
    pthread_mutex_unlock(&pauseGate.mutex);
}

static inline void snow_pause_point(X86SMP *smp)
{
    if (!atomic_load_explicit(&pauseGate.requested,memory_order_relaxed)) return;
    pthread_mutex_lock(&pauseGate.mutex);
    if (atomic_load(&pauseGate.requested)) {
        ++pauseGate.parked;
        pauseGate.cpus=smp ? smp->ncpu : 1;
        if (smp && pauseGate.parked==smp->ncpu)
            pauseGate.start=x86_smp_host_counter();
        while (atomic_load(&pauseGate.requested))
            pthread_cond_wait(&pauseGate.resume,&pauseGate.mutex);
        if (smp && pauseGate.parked==smp->ncpu) {
            uint64_t now=x86_smp_host_counter();
            __atomic_fetch_add(&smp->host_t0_cnt,now-pauseGate.start,__ATOMIC_SEQ_CST);
            // The pause is accounted for: no vCPU counts as stalled by it.
            for (unsigned c=0;c<smp->ncpu;c++)
                if (__atomic_load_n(&smp->vcpu[c].beat_cnt,__ATOMIC_SEQ_CST))
                    __atomic_store_n(&smp->vcpu[c].beat_cnt,now,__ATOMIC_SEQ_CST);
        }
        --pauseGate.parked;
    }
    pthread_mutex_unlock(&pauseGate.mutex);
}
