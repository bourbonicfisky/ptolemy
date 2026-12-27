// SPDX-License-Identifier: GPL-2.0-or-later
// The viewer's hold of each guest picture for a whole number of display refreshes.
#include "snow-frame-pace.h"
#include <assert.h>
#include <stdio.h>

// Pictures every 16.667 ms, each late by one of `jitter` (µs, in turn), on a
// display of `hz`: the longest and shortest time a picture stays up, in refreshes.
static void run(double hz, const int *jitter, unsigned count, bool paced, unsigned *least, unsigned *most, unsigned *shown)
{
    SnowFramePace p={0};
    unsigned hold=paced ? snow_pace_hold(1/hz) : 1, up=0;
    uint64_t current=0;
    *least=1000; *most=0; *shown=0;
    for (unsigned tick=0;tick<(unsigned)(hz*4);tick++) {
        double now=tick*1e6/hz+137;
        uint64_t newest=0;
        for (uint64_t n=1;;n++) {
            if ((double)(n-1)*16666.667+jitter[(n-1)%count]>now) break;
            newest=n;
        }
        if (!newest) continue;
        if (snow_pace_show(&p,newest,hold)) {
            if (current>20) { // the first pictures settle the phase
                if (up<*least) *least=up;
                if (up>*most) *most=up;
            }
            assert(newest>current);
            current=newest;
            up=0;
            (*shown)++;
        }
        up++;
    }
}

int main(void)
{
    assert(snow_pace_hold(1/240.0)==4 && snow_pace_hold(1/239.76)==4 && snow_pace_hold(1/120.0)==2);
    assert(snow_pace_hold(1/144.0)==2 && snow_pace_hold(1/60.0)==1 && snow_pace_hold(1/59.94)==1);
    assert(snow_pace_hold(1/100.0)==1 && snow_pace_hold(1/50.0)==1 && snow_pace_hold(0)==1 && snow_pace_hold(1e-9)==1);
    // A picture alone goes up at the first refresh, and again after a pause.
    SnowFramePace p={0};
    assert(snow_pace_show(&p,7,4) && !snow_pace_show(&p,7,4) && !snow_pace_show(&p,8,4) && !snow_pace_show(&p,8,4));
    assert(snow_pace_show(&p,9,4) && p.shown==9); // the fourth refresh: 8 was never shown
    for (int i=0;i<10;i++) assert(!snow_pace_show(&p,9,4));
    assert(snow_pace_show(&p,10,4));
    // The guest's measured lateness, 9 to 17 ms after its vertical blank.
    static const int late[]={10500,13200,12200,12700,11000,15800,13100,14900,11900,14400,12000,14500,12000,14300,16900,9200};
    unsigned least,most,shown;
    run(240,late,16,false,&least,&most,&shown);
    assert(least<4 && most>4); // unpaced: uneven
    run(240,late,16,true,&least,&most,&shown);
    assert(least==4 && most==4 && shown>=236);
    run(120,late,16,true,&least,&most,&shown);
    assert(least==2 && most==2 && shown>=236);
    // At 60 Hz nothing can be held: a picture that comes just after a refresh waits for the next one.
    run(60,late,16,true,&least,&most,&shown);
    printf("60 Hz: %u to %u refreshes, %u pictures in 4 s\n",least,most,shown);
    assert(least==1 && most<=3 && shown>=180);
    // A display slightly slower than four refreshes per picture skips one now and then, and never shows one early.
    run(239.0,late,16,true,&least,&most,&shown);
    assert(least==4 && most<=5 && shown>=230);
    puts("PASS Snow Leopard pictures stay up a whole number of display refreshes");
    return 0;
}
