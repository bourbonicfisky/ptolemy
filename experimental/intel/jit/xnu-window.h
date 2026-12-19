// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "xnu-image.h"
int pt_xnu_run(int argc, char **argv);
bool pt_xnu_frame_pending(void);
bool pt_xnu_present(const uint8_t *pixels, uint64_t steps, unsigned width, unsigned height);
#include "../../../include/hid.h"
void pt_xnu_pause(bool pause);
// Hard reset: the session ends with status 78 and main restarts it.
void pt_xnu_reset(void);
void pt_xnu_input(PtHid *);
// Disk images for the running machine, from any viewer thread: 0 or an
// errno. Eject without force fails with EPERM while the guest has the
// volume mounted. State is SNOW_MEDIA_EMPTY, _INSERTED or _CHANGING.
int pt_xnu_media_insert(const char *path,bool optical);
int pt_xnu_media_eject(bool force);
int pt_xnu_media_state(void);
// CPU thread, once per refresh: whether the guest's cursor is visible.
void pt_xnu_cursor(bool shown);
