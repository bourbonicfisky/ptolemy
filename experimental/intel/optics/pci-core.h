// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
enum { PT_WIDTH = 640, PT_HEIGHT = 480, PT_DMA_BYTES = 65536 };
typedef struct PtRadeon PtRadeon;
unsigned pt_optics_vram_mb(void);
int pt_optics_has_metal(void);
int pt_optics_drain(PtRadeon *);
int pt_optics_drain_at(PtRadeon *, uint64_t);
uint64_t pt_radeon_service(PtRadeon *, uint64_t);
typedef int (*PtPage)(void *, const uint8_t *, size_t, uint64_t, int, uint64_t *);
PtRadeon *pt_optics_new(int, uint8_t *, size_t, PtPage, void *, void (*)(void *, int), void (*)(void *, uint64_t, size_t));
PtRadeon *pt_optics_new_async(int, uint8_t *, size_t, PtPage, void *, void (*)(void *, int), void (*)(void *, uint64_t, size_t));
void pt_optics_config(PtRadeon *, const uint8_t *);
void *pt_scan_open(void *, size_t);
void pt_scan_close(void *);
int pt_scan_write(void *, void *, unsigned, unsigned);
int optics_frontend_export(PtRadeon *, unsigned, unsigned, void *,
                           int (*)(void *, void *, unsigned, unsigned));
int pt_optics_scan(PtRadeon *, uint8_t *, unsigned, unsigned);
int pt_radeon_mmio(PtRadeon *, uint32_t, uint8_t *, unsigned, int);
int pt_radeon_vram(PtRadeon *, uint32_t, uint8_t *, unsigned, int);
int pt_radeon_reset(PtRadeon *);
void pt_radeon_close(PtRadeon *);
void pt_optics_report(PtRadeon *, uint64_t *reported_draws, int force);
int pt_radeon_snapshot_save(PtRadeon *, FILE *);
int pt_radeon_snapshot_load(PtRadeon *, FILE *);
