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
typedef struct {
    void (*direct_map)(void *, uint8_t *, size_t, int);
    int (*vram_protect)(void *, uint64_t, uint64_t, unsigned);
    void (*vram_guard)(void *, int (*)(void *, uint64_t, uint64_t, int, uint64_t, uint32_t), void *);
} PtOpticsDirect;
PtRadeon *pt_optics_new(int, uint8_t *, size_t, PtPage, void *, void (*)(void *, int), void (*)(void *, uint64_t, size_t));
PtRadeon *pt_optics_new_async(int, uint8_t *, size_t, PtPage, void *, void (*)(void *, int), void (*)(void *, uint64_t, size_t));
PtRadeon *pt_optics_new_direct(int, int, uint8_t *, size_t, PtPage, void *, void (*)(void *, int),
                               void (*)(void *, uint64_t, size_t), const PtOpticsDirect *);
void pt_optics_config(PtRadeon *, const uint8_t *);
void *pt_scan_open(void *, size_t);
void pt_scan_close(void *);
int pt_scan_write(void *, void *, unsigned, unsigned);
int optics_frontend_export(PtRadeon *, unsigned, unsigned, void *,
                           int (*)(void *, void *, unsigned, unsigned));
int pt_optics_scan(PtRadeon *, uint8_t *, unsigned, unsigned);
typedef struct {
    void *metal_texture;
    void *metal_buffer;
    const uint8_t *pixels;
    uint32_t width, height, bpp, line;
    uint64_t epoch, seq;
    unsigned slot;
} PtOpticsFrame;
int pt_optics_frame_acquire(PtRadeon *, PtOpticsFrame *);
// The oldest frame published after that one, or the newest when there is none.
int pt_optics_frame_acquire_after(PtRadeon *, const PtOpticsFrame *after, PtOpticsFrame *);
// One more reference to a frame the caller holds; each is released separately.
int pt_optics_frame_retain(PtRadeon *, const PtOpticsFrame *);
void pt_optics_frame_release(PtRadeon *, const PtOpticsFrame *);
int pt_radeon_mmio(PtRadeon *, uint32_t, uint8_t *, unsigned, int);
int pt_radeon_vram(PtRadeon *, uint32_t, uint8_t *, unsigned, int);
int pt_radeon_reset(PtRadeon *);
void pt_radeon_close(PtRadeon *);
void pt_optics_report(PtRadeon *, uint64_t *reported_draws, int force);
int pt_radeon_snapshot_save(PtRadeon *, FILE *);
int pt_radeon_snapshot_load(PtRadeon *, FILE *);
