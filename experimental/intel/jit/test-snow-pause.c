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

// A processor stuck in host code for 150 ms, between two visits to its loop.
static void *stalled(void *arg)
{
    X86SMP *smp=arg;
    x86_smp_beat(smp,1,true);
    usleep(150000);
    x86_smp_beat(smp,1,true);
    x86_smp_beat(smp,1,false); // then halts
    __atomic_store_n(&smp->vcpu[1].beat_cnt,0,__ATOMIC_SEQ_CST);
    return NULL;
}

static uint64_t ms(const X86SMP *smp,uint64_t ticks) { (void)smp; return ticks/2000000u; }

// The other processor keeps visiting its loop and reading the guest clock.
static void stall_guard(bool guard,bool in_slice,bool halted)
{
    X86SMP smp;
    pthread_t t;
    assert(x86_smp_init(&smp,2,0));
    if (!guard) smp.stall_grace_cnt=0;
    smp.vcpu[1].slice_seq=in_slice;
    uint64_t before=x86_smp_now_ticks(&smp), last=before;
    if (halted) {
        x86_smp_beat(&smp,1,false);
        smp.vcpu[1].beat_cnt=0;
    } else assert(!pthread_create(&t,NULL,stalled,&smp));
    uint64_t start=x86_smp_host_counter();
    while (x86_smp_host_counter()-start<smp.cnt_freq/4) { // 250 ms
        x86_smp_beat(&smp,0,true);
        uint64_t now=x86_smp_now_ticks(&smp);
        assert(now>=last); // never backwards
        last=now;
        usleep(200);
    }
    if (!halted) assert(!pthread_join(t,NULL));
    uint64_t passed=ms(&smp,x86_smp_now_ticks(&smp)-before);
    bool held=guard && !in_slice && !halted;
    if (held) {
        // 150 ms stall, 20 ms grace: about 130 ms never reach the guest.
        assert(smp.holds==1 && !smp.hold_timeouts && passed>=100 && passed<=160);
        assert(smp.max_held_cnt*1000/smp.cnt_freq>=100);
    } else assert(!smp.holds && passed>=245);
    assert(!smp.hold_cnt);
    x86_smp_destroy(&smp);
}

// Both processors away for the same 150 ms (one works under a lock, the
// other queues for it), then back within moments of each other.
static void *together(void *arg)
{
    X86SMP *smp=arg;
    usleep(150000);
    x86_smp_beat(smp,1,true);
    x86_smp_beat(smp,1,false);
    __atomic_store_n(&smp->vcpu[1].beat_cnt,0,__ATOMIC_SEQ_CST);
    return NULL;
}

static void stall_together(unsigned late_us)
{
    X86SMP smp;
    pthread_t t;
    assert(x86_smp_init(&smp,2,0));
    x86_smp_beat(&smp,0,true);
    x86_smp_beat(&smp,1,true);
    uint64_t before=x86_smp_now_ticks(&smp);
    assert(!pthread_create(&t,NULL,together,&smp));
    usleep(150000+late_us);
    x86_smp_beat(&smp,0,true);
    assert(!pthread_join(t,NULL));
    x86_smp_beat(&smp,0,true);
    uint64_t passed=ms(&smp,x86_smp_now_ticks(&smp)-before);
    // Only the grace time and the moments around the return reach the guest.
    assert(smp.holds==1 && passed>=15 && passed<=60 && !smp.hold_cnt);
    x86_smp_destroy(&smp);
}

static void *never_back(void *arg)
{
    X86SMP *smp=arg;
    x86_smp_beat(smp,1,true);
    while (!__atomic_load_n(&smp->stop,__ATOMIC_ACQUIRE)) usleep(1000);
    return NULL;
}

// A peer that never returns (it may be waiting for us): give up after the
// limit and do not hold again for the same stall.
static void stall_limit(void)
{
    X86SMP smp;
    pthread_t t;
    assert(x86_smp_init(&smp,2,0));
    smp.stall_limit_cnt=smp.cnt_freq/20; // 50 ms
    assert(!pthread_create(&t,NULL,never_back,&smp));
    usleep(40000);
    uint64_t start=x86_smp_host_counter();
    for (unsigned i=0;i<200;i++) { x86_smp_beat(&smp,0,true); usleep(500); }
    uint64_t took=(x86_smp_host_counter()-start)*1000/smp.cnt_freq;
    assert(smp.holds==1 && smp.hold_timeouts==1 && took<400);
    __atomic_store_n(&smp.stop,1u,__ATOMIC_RELEASE);
    assert(!pthread_join(t,NULL));
    x86_smp_destroy(&smp);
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
    // The Mac sleeps and wakes. A machine the user paused stays paused.
    assert(!pthread_create(&a,NULL,worker,&smp) && !pthread_join(a,NULL));
    snow_pause_set(true);
    assert(!pthread_create(&a,NULL,worker,&smp));
    assert(!pthread_create(&b,NULL,worker,&smp));
    snow_pause_sleep(true);
    assert(pauseGate.parked==2);
    snow_pause_sleep(false);
    usleep(20000);
    assert(pauseGate.parked==2);
    snow_pause_sleep(true);
    snow_pause_set(false);
    usleep(20000);
    assert(pauseGate.parked==2);
    base=smp.host_t0_cnt;
    snow_pause_sleep(false);
    assert(!pthread_join(a,NULL) && !pthread_join(b,NULL));
    assert(smp.host_t0_cnt-base>=smp.cnt_freq/25); // both pauses are taken out
    snow_pause_set(true);
    assert(!pthread_create(&a,NULL,worker,NULL));
    wait_parked(1);
    snow_pause_stop();
    assert(!pthread_join(a,NULL));
    snow_pause_set(true);
    snow_pause_point(NULL);
    x86_smp_destroy(&smp);
    puts("PASS partial pause, rapid resume, dual clock freeze, sleep of the Mac and exit while paused");
    alarm(20);
    stall_guard(true,false,false);
    stall_guard(false,false,false); // guard off
    stall_guard(true,true,false);   // peer inside translated code: not a host stall
    stall_guard(true,false,true);   // peer halted
    stall_together(0);
    stall_together(3000); // the other one back first
    stall_limit();
    puts("PASS stall guard: clock held for a stuck peer, shared stall removed, monotonic, off for slices and halts, bounded");
}
