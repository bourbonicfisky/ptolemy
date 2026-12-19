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
