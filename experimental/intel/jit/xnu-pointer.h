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
