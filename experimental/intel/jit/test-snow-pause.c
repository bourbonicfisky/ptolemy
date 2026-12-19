// SPDX-License-Identifier: GPL-2.0-or-later
#define _DARWIN_C_SOURCE
#include "snow-pause.h"
#include <assert.h>
#include <stdio.h>
#include <unistd.h>

static void *worker(void *arg)
{
    snow_pause_point(arg);
    return NULL;
}

static void wait_parked(unsigned count)
{
    for (unsigned i=0;i<2000;++i) {
        pthread_mutex_lock(&pauseGate.mutex);
        unsigned n=pauseGate.parked;
        pthread_mutex_unlock(&pauseGate.mutex);
        if (n==count) return;
        usleep(1000);
    }
    assert(0 && "worker failed to park");
}

int main(void)
{
    alarm(10);
    pthread_t a,b;
    X86SMP smp;
    assert(x86_smp_init(&smp,2,0));
    snow_pause_set(true);
    assert(!pthread_create(&a,NULL,worker,&smp));
    wait_parked(1);
    uint64_t base=smp.host_t0_cnt;
    snow_pause_set(false);
    assert(!pthread_join(a,NULL));
    assert(base==smp.host_t0_cnt);
    for (int i=0;i<12;i++) {
        snow_pause_set(true);
        assert(!pthread_create(&a,NULL,worker,&smp));
        assert(!pthread_create(&b,NULL,worker,&smp));
        snow_pause_set(false);
        assert(!pthread_join(a,NULL) && !pthread_join(b,NULL));
    }
    snow_pause_set(true);
    uint64_t before=x86_smp_now_ticks(&smp);
    assert(!pthread_create(&a,NULL,worker,&smp));
    assert(!pthread_create(&b,NULL,worker,&smp));
    wait_parked(2);
    uint64_t start=x86_smp_host_counter();
    usleep(50000);
    uint64_t elapsed=x86_smp_host_counter()-start;
    snow_pause_set(false);
    assert(!pthread_join(a,NULL) && !pthread_join(b,NULL));
    assert(smp.host_t0_cnt-base>=elapsed && x86_smp_now_ticks(&smp)>=before);
    snow_pause_set(true);
    assert(!pthread_create(&a,NULL,worker,NULL));
    wait_parked(1);
    snow_pause_stop();
    assert(!pthread_join(a,NULL));
    snow_pause_set(true);
    snow_pause_point(NULL);
    x86_smp_destroy(&smp);
    puts("PASS partial pause, rapid resume, dual clock freeze and exit while paused");
}
