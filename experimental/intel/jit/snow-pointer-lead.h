// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>

// The guest moves its own hardware cursor: a pointer report reaches it over
// USB, its window server places the cursor, and the viewer draws that at the
// next refresh. The Mac's pointer is hidden meanwhile, so the picture of the
// pointer trails the hand by that whole path. Draw the guest's cursor image
// where the Mac's pointer is instead.
//
// The cursor registers give the image's top-left corner, not the point that
// follows the mouse. That offset is learned for each image whenever the hand
// and the guest's cursor have both come to rest, and remembered, so an arrow
// that returns after an I-beam leads again at once. Until an image's offset
// is known, and while the guest keeps its cursor somewhere else (a program
// that places it itself), the guest's own position is shown.
enum { SNOW_LEAD_IMAGES=16 };
#define SNOW_LEAD_REST_NS UINT64_C(120000000) // both still this long: at rest
#define SNOW_LEAD_AWAY_NS UINT64_C(600000000) // apart this long at rest: the guest has its own idea

typedef struct {
    struct { uint32_t key; int16_t x, y; bool known; } image[SNOW_LEAD_IMAGES];
    unsigned next;
    bool valid, away;
    int host_x, host_y, guest_x, guest_y;
    uint64_t host_since, guest_since;
} SnowPointerLead;

// The guest pixel a tablet report addresses (xnu_tablet_axis: the middle
// 85% of the axis covers the desktop).
static inline int snow_lead_pixel(int32_t axis, unsigned size)
{
    double f=((double)axis/32767-0.075)/0.85;
    int p=(int)(f*size);
    return p<0 ? 0 : p>=(int)size ? (int)size-1 : p;
}

// Once per refresh. key identifies the cursor image. host_valid: the Mac's
// pointer is hidden over the guest and its reports go to the guest's tablet.
// Returns true when the image leads at (*left,*top) instead of the guest's.
static inline bool snow_lead_place(SnowPointerLead *l, uint64_t now_ns, uint32_t key, bool host_valid,
                                   int host_x, int host_y, int guest_left, int guest_top, int *left, int *top)
{
    if (host_valid!=l->valid || host_x!=l->host_x || host_y!=l->host_y) {
        l->valid=host_valid; l->host_x=host_x; l->host_y=host_y;
        l->host_since=now_ns;
    }
    // An animated cursor changes its image, not its place, while at rest.
    if (guest_left!=l->guest_x || guest_top!=l->guest_y) {
        l->guest_x=guest_left; l->guest_y=guest_top;
        l->guest_since=now_ns;
    }
    *left=guest_left; *top=guest_top;
    if (!host_valid) { l->away=false; return false; }
    unsigned at=SNOW_LEAD_IMAGES;
    for (unsigned i=0;i<SNOW_LEAD_IMAGES;i++)
        if (l->image[i].known && l->image[i].key==key) { at=i; break; }
    uint64_t host_rest=now_ns-l->host_since, guest_rest=now_ns-l->guest_since;
    if (host_rest>=SNOW_LEAD_REST_NS && guest_rest>=SNOW_LEAD_REST_NS) {
        int dx=host_x-guest_left, dy=host_y-guest_top;
        bool inside=dx>=-2 && dx<66 && dy>=-2 && dy<66;
        // A known offset moves by a pixel of rounding, not across the image.
        bool same=at<SNOW_LEAD_IMAGES && dx-l->image[at].x>=-3 && dx-l->image[at].x<=3 &&
                  dy-l->image[at].y>=-3 && dy-l->image[at].y<=3;
        // The guest's last move answered the hand's last move, or it has
        // had long enough to.
        bool replied=l->guest_since>=l->host_since, waited=host_rest>=SNOW_LEAD_AWAY_NS;
        bool near=at<SNOW_LEAD_IMAGES ? same : inside;
        if ((inside && replied) || (near && waited)) {
            if (at==SNOW_LEAD_IMAGES) {
                at=l->next;
                l->next=(l->next+1)%SNOW_LEAD_IMAGES;
            }
            l->image[at].key=key; l->image[at].x=(int16_t)dx; l->image[at].y=(int16_t)dy;
            l->image[at].known=true;
            l->away=false;
        } else if (!near && host_rest>=SNOW_LEAD_AWAY_NS) {
            l->away=true;
        }
    }
    if (at==SNOW_LEAD_IMAGES || l->away) return false;
    *left=host_x-l->image[at].x;
    *top=host_y-l->image[at].y;
    return true;
}
