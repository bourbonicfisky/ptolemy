// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "xnu-image.h"
#include "snow-cursor.h"
#ifdef PT_XNU_OPTICS
#include "../optics/pci-core.h"
#endif
int pt_xnu_run(int argc, char **argv);
bool pt_xnu_frame_pending(void);
bool pt_xnu_present(const uint8_t *pixels, uint64_t steps, unsigned width, unsigned height);
bool pt_xnu_window_closed(void);
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
void pt_xnu_attach_gpu(PtRadeon *card, SnowCursorState *cursor);
void pt_xnu_detach_gpu(void);
#endif
#include "../../../include/hid.h"
void pt_xnu_pause(bool pause);
// The Mac is about to sleep or has woken: hold the machine still meanwhile.
void pt_xnu_sleep(bool asleep);
// Target CPU speed in percent (1..100). Pass 0 to query the current speed.
unsigned pt_xnu_cpu_speed(unsigned percent);
// Hard reset: the session ends with status 78 and main restarts it.
void pt_xnu_reset(void);
void pt_xnu_input(PtHid *);
// Disk images for the running machine, from any viewer thread but the
// main one: 0 or an errno. Insert takes any image, a .zip, or a whole
// external disk (/dev/diskN) and may run hdiutil or ask for a password.
// Eject without force fails with EPERM while the guest has the volume
// mounted. State is SNOW_MEDIA_EMPTY, _INSERTED or _CHANGING.
int pt_xnu_media_insert(const char *path);
int pt_xnu_media_eject(bool force);
int pt_xnu_media_state(void);
// CPU thread, once per refresh: whether the guest's cursor is visible.
void pt_xnu_cursor(bool shown);
// The time one guest frame should last to match the Mac's display: a whole
// number of its refreshes, in picoseconds. 0: the panel's own rate.
void pt_xnu_display_period(uint64_t picoseconds);
// Whether Finder, the Dock and the window server are running.
bool pt_xnu_desktop(void);
// Type the sharing tools installer into the guest, with Finder in front:
// 0, EAGAIN before the desktop is up, or EBUSY while a script is running.
int pt_xnu_install_tools(void);
bool pt_xnu_typing(void);
