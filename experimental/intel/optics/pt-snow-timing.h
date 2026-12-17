/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_SNOW_TIMING_H
#define PT_SNOW_TIMING_H

#include "qemu/thread.h"

enum {
    PT_SNOW_STARTUP_US = 30000000,
    PT_SNOW_INPUT_US = 160000,
    PT_SNOW_WAIT_US = 90,
};

void pt_snow_responsive_for(int64_t duration_us);
void pt_snow_wait_bql(QemuCond *cond);
void pt_snow_wait_short(QemuCond *cond, QemuMutex *mutex);

#endif
