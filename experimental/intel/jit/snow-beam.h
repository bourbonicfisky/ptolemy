// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../optics/rv-modes.h"

// The panel's beam: pixel clocks since power-on, from which the guest reads
// the scan line and the vertical blank interrupt is raised.
//
// A panel refreshes at its own rate (59.81 Hz for 1280x800) and the Mac's
// display at another (60.00 or 59.94 Hz, or a multiple). Left alone, the
// guest's pictures slide past the display's refreshes and one is shown a
// refresh too long every second or two: a hitch in every steady animation.
// The viewer therefore asks for one guest frame to last exactly a whole
// number of its display's refreshes, and the pixel clock is bent to suit,
// by at most 1.5%. The beam never jumps: a change of rate starts from the
// clock count reached so far.
typedef struct {
    uint64_t base_ns, base_clocks;
    uint64_t rate; // pixel clocks per 1000 seconds; 0: the panel's own
} SnowBeam;

static inline uint64_t snow_beam_nominal(const PtPanelMode *m) { return (uint64_t)m->khz*1000000u; }
static inline uint64_t snow_beam_rate(const SnowBeam *b, const PtPanelMode *m) { return b->rate ? b->rate : snow_beam_nominal(m); }

static inline uint64_t snow_beam_clocks(const SnowBeam *b, const PtPanelMode *m, uint64_t guest_ns)
{
    uint64_t since=guest_ns>b->base_ns ? guest_ns-b->base_ns : 0;
    return b->base_clocks+(uint64_t)((__uint128_t)since*snow_beam_rate(b,m)/UINT64_C(1000000000000));
}

// The first guest nanosecond at which the beam has counted this many clocks.
static inline uint64_t snow_beam_ns(const SnowBeam *b, const PtPanelMode *m, uint64_t clocks)
{
    if (clocks<=b->base_clocks) return b->base_ns;
    uint64_t rate=snow_beam_rate(b,m);
    return b->base_ns+(uint64_t)(((__uint128_t)(clocks-b->base_clocks)*UINT64_C(1000000000000)+rate-1)/rate);
}

// Make a frame last frame_ps picoseconds from now on (0: the panel's own
// rate). True when the rate changed. Requests further than 1.5% from the
// panel's rate fall back to it, and changes under 3 parts in a million are
// not worth a new base.
static inline bool snow_beam_lock(SnowBeam *b, const PtPanelMode *m, uint64_t now_ns, uint64_t frame_ps)
{
    uint64_t nominal=snow_beam_nominal(m), want=nominal, current=snow_beam_rate(b,m);
    if (frame_ps) {
        __uint128_t asked=(__uint128_t)m->htotal*m->vtotal*UINT64_C(1000000000000000)/frame_ps;
        want=asked>2*(__uint128_t)nominal ? 0 : (uint64_t)asked;
        uint64_t off=want>nominal ? want-nominal : nominal-want;
        if (off>nominal/1000*15) want=nominal;
    }
    uint64_t change=want>current ? want-current : current-want;
    if (change<=current/1000000*3) return false;
    b->base_clocks=snow_beam_clocks(b,m,now_ns);
    if (now_ns>b->base_ns) b->base_ns=now_ns;
    b->rate=want;
    return true;
}
