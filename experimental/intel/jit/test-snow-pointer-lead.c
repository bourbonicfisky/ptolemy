// SPDX-License-Identifier: GPL-2.0-or-later
// The viewer draws the guest's cursor image at the Mac pointer's position.
#include "snow-pointer-lead.h"
#include <assert.h>
#include <stdio.h>

#define MS UINT64_C(1000000)
int main(void)
{
    SnowPointerLead l={0};
    int x,y;
    uint64_t t=0;
    // An unknown image: the guest's position, until both have rested.
    assert(!snow_lead_place(&l,t,1,true,100,100,99,98,&x,&y) && x==99 && y==98);
    assert(!snow_lead_place(&l,t+=100*MS,1,true,100,100,99,98,&x,&y));
    assert(snow_lead_place(&l,t+=30*MS,1,true,100,100,99,98,&x,&y) && x==99 && y==98);
    // The hand moves: the image leads while the guest still shows the old place.
    assert(snow_lead_place(&l,t+=4*MS,1,true,160,130,99,98,&x,&y) && x==159 && y==128);
    assert(snow_lead_place(&l,t+=4*MS,1,true,220,170,130,110,&x,&y) && x==219 && y==168);
    // A new image (an I-beam, hot spot 4,9) while moving: the guest's own
    // position, then learned at rest, and the arrow is still remembered.
    assert(!snow_lead_place(&l,t+=4*MS,2,true,230,175,216,160,&x,&y) && x==216 && y==160);
    assert(!snow_lead_place(&l,t+=4*MS,2,true,230,175,226,166,&x,&y));
    assert(snow_lead_place(&l,t+=130*MS,2,true,230,175,226,166,&x,&y) && x==226 && y==166);
    assert(snow_lead_place(&l,t+=4*MS,2,true,300,175,226,166,&x,&y) && x==296 && y==166);
    assert(snow_lead_place(&l,t+=4*MS,1,true,300,175,290,170,&x,&y) && x==299 && y==173);
    // The guest stalls with the hand at rest elsewhere: nothing is learned
    // from the stale position, and the image stays with the hand.
    assert(snow_lead_place(&l,t+=4*MS,1,true,340,175,290,170,&x,&y) && x==339);
    assert(snow_lead_place(&l,t+=300*MS,1,true,340,175,290,170,&x,&y) && x==339 && y==173);
    // Half a second on, the guest evidently keeps its cursor there.
    assert(!snow_lead_place(&l,t+=400*MS,1,true,340,175,290,170,&x,&y) && x==290 && y==170);
    assert(!snow_lead_place(&l,t+=4*MS,1,true,350,175,290,170,&x,&y));
    // It follows again: at the next rest the image leads once more.
    assert(!snow_lead_place(&l,t+=4*MS,1,true,350,175,349,173,&x,&y));
    assert(snow_lead_place(&l,t+=130*MS,1,true,350,175,349,173,&x,&y) && x==349 && y==173);
    // A stale rest within reach of the image is not taken for its hot spot.
    assert(snow_lead_place(&l,t+=4*MS,1,true,360,175,349,173,&x,&y) && x==359);
    assert(snow_lead_place(&l,t+=200*MS,1,true,360,175,349,173,&x,&y) && x==359 && y==173);
    // The pointer leaves the guest, or the mouse is captured.
    assert(!snow_lead_place(&l,t+=4*MS,1,false,360,175,349,173,&x,&y) && x==349 && y==173);
    // More images than the table holds: the oldest is forgotten, never a wrong one used.
    for (uint32_t k=10;k<10+SNOW_LEAD_IMAGES;k++) {
        snow_lead_place(&l,t+=4*MS,k,true,50,50,40,40,&x,&y);
        assert(snow_lead_place(&l,t+=130*MS,k,true,50,50,40,40,&x,&y) && x==40 && y==40);
    }
    assert(!snow_lead_place(&l,t+=4*MS,1,true,60,60,40,40,&x,&y) && x==40);
    assert(snow_lead_pixel(2457,1920)==0 && snow_lead_pixel(30310,1920)==1919 && snow_lead_pixel(0,1920)==0);
    assert(snow_lead_pixel(16384,1920)==960);
    puts("PASS pointer lead: learned at rest, kept per image, yields to a guest that places its cursor");
    return 0;
}
