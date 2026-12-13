// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
#include <stddef.h>
enum { PT_WIDTH = 640, PT_HEIGHT = 480, PT_DMA_BYTES = 65536 };
typedef struct PtRadeon PtRadeon;
int pt_optics_has_metal(void);
int pt_optics_drain(PtRadeon *);
PtRadeon *pt_optics_new(int, uint8_t *, void *, void (*)(void *, int), void (*)(void *, uint64_t, size_t));
void pt_optics_config(PtRadeon *, const uint8_t *);
int pt_optics_scan(PtRadeon *, uint8_t *);
int pt_radeon_mmio(PtRadeon *, uint32_t, uint8_t *, unsigned, int);
int pt_radeon_vram(PtRadeon *, uint32_t, uint8_t *, unsigned, int);
int pt_radeon_reset(PtRadeon *);
void pt_radeon_close(PtRadeon *);
