// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "x86-system.h"

#ifdef PT_XNU_PRIMARY
#include "../optics/rv-modes.h"
extern const PtPanelMode *xnu_panel;
bool xnu_select_panel(const char *mode);
#define XNU_FB_WIDTH (xnu_panel->width)
#define XNU_FB_HEIGHT (xnu_panel->height)
#else
enum { XNU_FB_WIDTH=1024, XNU_FB_HEIGHT=768 };
#endif

#define XNU_BASE UINT64_C(0xffffff8000000000)
enum { XNU_ARGS = 0x80000, XNU_RAM = 64 << 20,
       XNU_DESKTOP_RAM = X86_VIDEO_BASE + X86_VIDEO_SIZE };

// Optional NULL-name terminated list for read-only execution tracing.
typedef struct {
    const char *name;
    uint64_t address;
} XnuSymbol;

// Load an uncompressed, fixed-address x86_64 kernel into fresh guest RAM.
// The input buffer must be separate from RAM. No guest code runs here.
bool xnu_load_root(const uint8_t *image, size_t length, const uint8_t *drivers,
              size_t driver_bytes, X86Memory *, X86System *, XnuSymbol *, const uint8_t *root_guid);
static inline bool xnu_load(const uint8_t *image, size_t length, const uint8_t *drivers,
                            size_t driver_bytes, X86Memory *mem, X86System *cpu, XnuSymbol *symbols)
{
    return xnu_load_root(image,length,drivers,driver_bytes,mem,cpu,symbols,NULL);
}

bool xnu_attach_smc(X86Memory *, X86System *, X86SMC *);

extern unsigned xnu_smp_ncpus;
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
extern bool xnu_probe_media;
#endif
