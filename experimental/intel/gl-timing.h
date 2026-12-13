// Host and guest clocks have independent timebases. Report durations locally.
#pragma once
#include <mach/mach_time.h>
#include <stdint.h>

static inline double meanMillis(uint64_t ticks, unsigned samples) {
    mach_timebase_info_data_t scale;
    if (!samples || mach_timebase_info(&scale) != KERN_SUCCESS) return 0;
    return (double)ticks * scale.numer / scale.denom / 1e6 / samples;
}
