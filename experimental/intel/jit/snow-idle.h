// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>

// Keep 60 Hz presentation on a rolling host deadline. Charging the
// polling delay to each new frame turns 5 ms checks into a 50 Hz cap.
// Discard missed deadlines after a long stall, without a catch-up burst.
static inline uint64_t snow_next_present(uint64_t due, uint64_t now)
{
    const uint64_t period=16666667;
    if (!due || now-due>=period/2) return now+period;
    return due+period;
}

// Only the single-CPU desktop needs pacing. Its active execution still
// advances by instruction count. At successive idle exits, charge elapsed
// guest time (2 GHz) against one rolling host deadline, so scheduler jitter
// does not accumulate. Never sleep off a long burst of active execution or
// try to catch up time lost to a long host stall, pause or snapshot restore.
typedef struct { uint64_t ticks, due_ns, wake_ns; } SnowIdleClock;

static inline uint64_t snow_idle_delay(SnowIdleClock *clock, uint64_t ticks, uint64_t now_ns)
{
    const uint64_t ms=1000000;
    uint64_t elapsed=(ticks-clock->ticks)/2;
    clock->ticks=ticks;
    if (!clock->due_ns || elapsed>5*ms || now_ns>clock->wake_ns+250*ms) {
        clock->wake_ns=clock->due_ns=now_ns;
        return 0;
    }
    clock->due_ns+=elapsed;
    if (clock->due_ns>now_ns+ms) clock->due_ns=now_ns+ms;
    // Short disk commits and scheduler stalls can cost tens of ms. Keep
    // at most 100 ms of lag and recover it gradually. Advance the lower
    // bound by 95% of guest time, allowing one frame of scheduler jitter.
    // Anchoring it to every late host wake would accumulate sleep overhead.
    if (now_ns>clock->due_ns+100*ms) clock->due_ns=now_ns-100*ms;
    uint64_t earliest=clock->wake_ns+elapsed-elapsed/20;
    uint64_t target=earliest>clock->due_ns ? earliest : clock->due_ns;
    if (target>now_ns+ms) target=now_ns+ms;
    clock->wake_ns=now_ns>target+ms ? now_ns-ms : target;
    return target>now_ns ? target-now_ns : 0;
}
