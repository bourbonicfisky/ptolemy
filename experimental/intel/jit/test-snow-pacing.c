// SPDX-License-Identifier: GPL-2.0-or-later
// Drive the actual PCI frontend at Snow's 1 ms and 0.5 ms service intervals, without a VM.
#include "frontend.h"
#include "../optics/pci-core.h"
#include <assert.h>
#include <stdlib.h>

static void map(void *ctx, uint8_t *bytes, size_t size, int mode)
{
    (void)ctx; (void)bytes; (void)size; (void)mode;
}

static int protect(void *ctx, uint64_t offset, uint64_t bytes, unsigned flags)
{
    (void)ctx; (void)offset; (void)bytes; (void)flags;
    return 0;
}

static void guard(void *ctx, int (*fault)(void *, uint64_t, uint64_t, int, uint64_t, uint32_t), void *opaque)
{
    (void)ctx; (void)fault; (void)opaque;
}

static void check_pacing(unsigned tick_us)
{
    static uint8_t ram[1 << 20];
    const PtOpticsDirect direct = {map, protect, guard};
    PtRadeon *card = pt_optics_new_direct(1, 0, ram, sizeof ram, NULL, NULL, NULL, NULL, &direct);
    assert(card);
    uint32_t mode[][2] = {{0xb00, 0}, {0x200, (1920/8-1)<<16}, {0x208, 1079<<16},
                          {0x22c, 1920/8}, {0x224, 0x8000}};
    for (unsigned i = 0; i < sizeof mode / sizeof *mode; i++)
        assert(!pt_radeon_mmio(card, mode[i][0], (uint8_t *)&mode[i][1], 4, 1));

    OpticsFrontendStats stats;
    unsigned frames = 0, prev = 0, min = 1000000, max = 0;
    for (unsigned us = tick_us; us <= 1000000; us += tick_us) {
        uint64_t now = us * 1000ull;
        // Change a pixel every tick to model continuous animation.
        assert(!pt_radeon_vram(card, 0x8000, (uint8_t *)&us, sizeof us, 1));
        uint64_t due = pt_radeon_service(card, now);
        assert(due > now && due - now <= 4166667);
        optics_frontend_stats(card, &stats);
        if (stats.copied_frames == frames) continue;
        assert(stats.copied_frames == frames + 1);
        if (frames >= 2) { // Exclude the initial mode set.
            if (us - prev < min) min = us - prev;
            if (us - prev > max) max = us - prev;
        }
        prev = us;
        frames++;
    }
    PtOpticsFrame frame = {0};
    assert(pt_optics_frame_acquire(card, &frame));
    fprintf(stderr, "Scanout %ux%u, %u us ticks, %u copies/guest second, gaps %u-%u us, shared Metal buffer %s\n",
            frame.width, frame.height, tick_us, frames, min, max, frame.metal_buffer ? "yes" : "no");
    assert(frame.width == 1920 && frame.height == 1080);
    assert(frames == 60 && min == 17000 - tick_us && max == 17000);
    assert(frame.metal_buffer && frame.pixels);
    // A long pause should drop missed refreshes. Hold the previous frame as
    // the presenter would until its command buffer completes.
    optics_frontend_stats(card, &stats);
    uint64_t before = stats.copied_frames;
    // A change at the very end of the last row must also get through.
    uint32_t pixel = 0xff123456;
    assert(!pt_radeon_vram(card, 0x8000 + 1920*1080*4 - 4, (uint8_t *)&pixel, 4, 1));
    for (unsigned i = 0; i < 10; i++)
        pt_radeon_service(card, 1201000000ull + i * 1000000ull);
    optics_frontend_stats(card, &stats);
    assert(stats.copied_frames == before + 1);
    for (unsigned i = 0; i < 1000; i++)
        pt_radeon_service(card, 1211000000ull + i * 1000000ull);
    optics_frontend_stats(card, &stats);
    assert(stats.copied_frames == before + 1 && stats.reused_frames == 60);
    PtOpticsFrame next = {0};
    assert(pt_optics_frame_acquire(card, &next));
    assert(next.metal_buffer && next.metal_buffer != frame.metal_buffer);
    pt_optics_frame_release(card, &next);
    pt_optics_frame_release(card, &frame);
    pt_radeon_close(card);
}

int main(void)
{
    setenv("PT_XNU_VRAM", "64", 1);
    setenv("OPTICS_DIRECT_VRAM", "1", 1);
    unsetenv("OPTICS_RENDER_OWNER");
    unsetenv("OPTICS_DEPTH_IO");
    assert(pt_optics_has_metal());
    check_pacing(1000);
    check_pacing(500);
    return 0;
}
