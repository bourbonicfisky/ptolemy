// SPDX-License-Identifier: GPL-2.0-or-later
// Keep the Optics and QEMU type namespaces in separate translation units.
#include "frontend.h"
#include "pci-core.h"
#include <time.h>
#include <unistd.h>

int optics_draw_reference(void *, PtRadeon *, const OpticsDraw *, const char **);

extern void *MTLCreateSystemDefaultDevice(void);

int pt_optics_has_metal(void)
{
    return MTLCreateSystemDefaultDevice() != NULL;
}

int pt_optics_drain(PtRadeon *card)
{
    // Keep submission synchronous for this single-CPU probe, including
    // Metal materialization and deferred scratch register writes.
    for (unsigned i = 0; i < 5000; i++) {
        if (optics_frontend_idle(card)) return 1;
        pt_radeon_service(card, clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
        usleep(1000);
    }
    return 0;
}

PtRadeon *pt_optics_new(int metal, uint8_t *ram, void *opaque, void (*irq)(void *, int),
                        void (*written)(void *, uint64_t, size_t))
{
    PtRadeonConfig config = {
        .ram = {ram, PT_DMA_BYTES, NULL}, .width = PT_WIDTH, .height = PT_HEIGHT, .vram_mb = 64,
        .irq = irq, .irq_opaque = opaque, .ram_written = written, .map_opaque = opaque
    };
    static const OpticsExecutor reference = {.draw = optics_draw_reference};
    optics_frontend_set_executor(metal ? optics_metal_executor() : &reference);
    PtRadeon *card = NULL;
    return pt_radeon_create(&card, &config) ? NULL : card;
}

void pt_optics_config(PtRadeon *card, const uint8_t *pci)
{
    pt_radeon_config(card, pci, NULL);
}

int pt_optics_scan(PtRadeon *card, uint8_t *out)
{
    uint32_t w, h, bpp, line;
    size_t size = PT_WIDTH * PT_HEIGHT * 4;
    return optics_frontend_scanout(card, out, size, &w, &h, &bpp, &line) == size &&
           w == PT_WIDTH && h == PT_HEIGHT && bpp == 32 && line == PT_WIDTH * 4;
}
