// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Snow Leopard draws 60 pictures a second and a 120 or 240 Hz Mac display
// refreshes two or four times for each. The guest finishes a picture anywhere
// from 9 to 17 ms after its vertical blank, so showing each one at the first
// refresh after it arrives leaves one up for three refreshes and the next for
// five. While pictures follow each other, keep every one up for a whole number
// of refreshes instead. Only the newest is ever shown: when two arrive within
// one hold (the guest's 60.00 Hz against a display's 59.94) one is skipped.
typedef struct { uint64_t shown; unsigned held; } SnowFramePace;

// Refreshes one guest picture stays up: 4 at 240 Hz, 2 at 120 or 144 Hz,
// 1 at 60 or 100 Hz and when the period is not known.
static inline unsigned snow_pace_hold(double refresh_seconds)
{
    if (!(refresh_seconds > 0.001)) return 1;
    double n=(1.0/60.0)/refresh_seconds+0.1;
    return n < 1 ? 1 : n > 8 ? 8 : (unsigned)n;
}

// Once per display refresh, with the number of the newest published picture
// (never 0). True: show it at this refresh. A picture that arrives after the
// one before has had its refreshes goes up at once, so a single change is
// never held back.
static inline bool snow_pace_show(SnowFramePace *p, uint64_t newest, unsigned hold)
{
    if (p->held < 1000) p->held++;
    if (newest == p->shown) return false;
    if (p->shown && p->held < hold) return false;
    p->shown=newest;
    p->held=0;
    return true;
}
