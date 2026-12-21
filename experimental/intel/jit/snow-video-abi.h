// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
#define SNOW_VIDEO_LEAF 0x50545631u
typedef struct { uint32_t session,frame,ptr,n; } SnowVideoRequest;
