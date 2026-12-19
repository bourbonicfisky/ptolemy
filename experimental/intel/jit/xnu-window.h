// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "xnu-image.h"
int pt_xnu_run(int argc, char **argv);
bool pt_xnu_frame_pending(void);
bool pt_xnu_present(const uint8_t *pixels, uint64_t steps, unsigned width, unsigned height);
#include "../../../include/hid.h"
void pt_xnu_pause(bool pause);
void pt_xnu_input(PtHid *);
