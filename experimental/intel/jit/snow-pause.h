// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "x86-smp.h"
#include <stdatomic.h>

// Only park at dispatch boundaries, outside device and translation locks.
// The last CPU in and first CPU out delimit the frozen clock interval.
static struct {
    pthread_mutex_t mutex;
    pthread_cond_t resume;
    atomic_bool requested;
    bool stopped;
    unsigned parked;
    uint64_t start;
} pauseGate={.mutex=PTHREAD_MUTEX_INITIALIZER,.resume=PTHREAD_COND_INITIALIZER};

static void snow_pause_set(bool pause)
{
    pthread_mutex_lock(&pauseGate.mutex);
    atomic_store(&pauseGate.requested,pause && !pauseGate.stopped);
    if (!pause) pthread_cond_broadcast(&pauseGate.resume);
    pthread_mutex_unlock(&pauseGate.mutex);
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
