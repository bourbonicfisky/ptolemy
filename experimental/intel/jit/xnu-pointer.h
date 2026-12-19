// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <math.h>
#include <stdint.h>

// Snow Leopard maps the middle 85% of the tablet to the visible desktop.
// Pass normalized, top-left coordinates after removing any letterboxing.
static inline int32_t xnu_tablet_axis(double fraction)
{
    return lround((0.075+0.85*fmax(0,fmin(1,fraction)))*32767);
}

enum { XNU_FIT, XNU_INTEGER, XNU_STRETCH };
typedef struct { double width,height; } XnuViewport;

// Use physical pixels for integer scaling on Retina displays. Fall back to
// aspect fit when the available area cannot hold even one native frame.
static inline XnuViewport xnu_viewport(int mode,double w,double h,double iw,double ih,double density)
{
    if (w<=0 || h<=0 || iw<=0 || ih<=0) return (XnuViewport){0,0};
    if (mode==XNU_STRETCH) return (XnuViewport){w,h};
    double scale=fmin(w/iw,h/ih);
    if (mode==XNU_INTEGER && scale*density>=1) scale=floor(scale*density)/density;
    return (XnuViewport){iw*scale,ih*scale};
}

// Automatic mouse capture. A game hides the guest cursor and reads relative
// motion, which the absolute tablet cannot supply past the screen edges. The
// guest also hides the cursor while the user types, but shows it again at
// the first pointer motion. So capture only once the cursor has stayed hidden
// through sustained motion, and release when the guest shows it again.
enum { XNU_AUTO_NONE, XNU_AUTO_CAPTURE, XNU_AUTO_RELEASE };
enum { XNU_AUTO_MOVES = 8 };
#define XNU_AUTO_HIDDEN_NS UINT64_C(700000000) // hidden this long, and
#define XNU_AUTO_MOTION_NS UINT64_C(400000000) // still hidden this long after the first motion
#define XNU_AUTO_SHOWN_NS UINT64_C(250000000)  // shown this long before an automatic release
typedef struct {
    bool hidden, declined; // declined: the user released while the cursor was still hidden
    uint64_t since_ns, first_move_ns;
    unsigned moves; // absolute pointer reports sent since the cursor was hidden
} XnuAutoCapture;

static inline void xnu_auto_cursor(XnuAutoCapture *a,bool shown,uint64_t now_ns)
{
    if (a->hidden==!shown) return;
    a->hidden=!shown;
    a->since_ns=now_ns;
    a->moves=0;
    if (shown) a->declined=false;
}

static inline void xnu_auto_moved(XnuAutoCapture *a,uint64_t now_ns)
{
    if (!a->hidden) return;
    if (!a->moves) a->first_move_ns=now_ns;
    if (a->moves<XNU_AUTO_MOVES) a->moves++;
}

// The user released the mouse by hand: do not take it back until the guest
// has shown its cursor again.
static inline void xnu_auto_released(XnuAutoCapture *a)
{
    if (a->hidden) a->declined=true;
}

// eligible: the viewer is frontmost, running and the pointer is over the guest.
// automatic: the current capture was started by this logic, not by the user.
static inline int xnu_auto_decide(const XnuAutoCapture *a,bool captured,bool automatic,bool eligible,uint64_t now_ns)
{
    if (captured)
        return automatic && !a->hidden && now_ns-a->since_ns>=XNU_AUTO_SHOWN_NS ? XNU_AUTO_RELEASE : XNU_AUTO_NONE;
    return eligible && a->hidden && !a->declined && a->moves>=XNU_AUTO_MOVES &&
        now_ns-a->since_ns>=XNU_AUTO_HIDDEN_NS && now_ns-a->first_move_ns>=XNU_AUTO_MOTION_NS
        ? XNU_AUTO_CAPTURE : XNU_AUTO_NONE;
}
