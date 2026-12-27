// SPDX-License-Identifier: GPL-2.0-or-later
// The panel's beam, at its own rate and bent to the Mac display's.
#include "snow-beam.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    for (unsigned p=0;p<sizeof pt_panels/sizeof *pt_panels;p++) {
        const PtPanelMode *m=&pt_panels[p];
        SnowBeam b={0};
        uint64_t frame=(uint64_t)m->htotal*m->vtotal;
        // Untouched it is the panel's pixel clock, as before.
        for (uint64_t ns=0;ns<UINT64_C(4000000000000);ns+=UINT64_C(987654321))
            assert(snow_beam_clocks(&b,m,ns)==(uint64_t)((__uint128_t)ns*m->khz/1000000));
        // Four refreshes of a 239.76 Hz display for every frame.
        uint64_t now=UINT64_C(7200123456789), before=snow_beam_clocks(&b,m,now), ps=4*UINT64_C(4170837504);
        assert(snow_beam_lock(&b,m,now,ps) && snow_beam_clocks(&b,m,now)==before);
        assert(!snow_beam_lock(&b,m,now+5,ps) && !snow_beam_lock(&b,m,now+5,ps+20000));
        // An hour on, the 215,784 frames have each taken that long, to within a pixel clock or two.
        uint64_t hour=UINT64_C(3600000000000), frames=hour*1000/ps;
        uint64_t got=snow_beam_clocks(&b,m,now+hour)-before, want=frames*frame+(hour*1000%ps)*frame/ps;
        assert(got+4>=want && got<=want+4);
        // Time never runs backwards across a change, and the inverse lands on the clock asked for.
        uint64_t last=0;
        unsigned changes=0;
        for (uint64_t ns=now+1000;ns<now+60000000;ns+=1009) {
            if (changes==0 && ns>=now+20000000) { assert(snow_beam_lock(&b,m,ns,4*UINT64_C(4166666667))); changes++; }
            if (changes==1 && ns>=now+40000000) {
                // Back to the panel's own, unless that is the same rate already (1920x1080 is 60.000 Hz).
                uint64_t was=b.rate, own=snow_beam_nominal(m);
                assert(snow_beam_lock(&b,m,ns,0) ? b.rate==own : (was>own ? was-own : own-was)<=own/1000000*3);
                changes++;
            }
            uint64_t c=snow_beam_clocks(&b,m,ns);
            assert(c>=last);
            last=c;
            uint64_t at=snow_beam_ns(&b,m,c+frame);
            assert(snow_beam_clocks(&b,m,at)>=c+frame && snow_beam_clocks(&b,m,at-1)<c+frame);
        }
        // A 50 Hz display, or a request that makes no sense, leaves the panel's own rate.
        assert(!snow_beam_lock(&b,m,now+70000000,UINT64_C(20000000000)) && !snow_beam_lock(&b,m,now+70000000,1));
    }
    puts("PASS panel beam: its own rate, locked to the display's within 1.5%, continuous across changes");
    return 0;
}
