// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "x86-system.h"

#ifdef PT_XNU_PRIMARY
#include "../optics/rv-modes.h"
extern const PtPanelMode *xnu_panel;
bool xnu_select_panel(const char *mode);
const uint8_t *xnu_panel_edid(void); // the selected panel's 128 bytes
#define XNU_FB_WIDTH (xnu_panel->width)
#define XNU_FB_HEIGHT (xnu_panel->height)
#else
enum { XNU_FB_WIDTH=1024, XNU_FB_HEIGHT=768 };
#endif

#define XNU_BASE UINT64_C(0xffffff8000000000)
enum { XNU_ARGS = 0x80000, XNU_RAM = 64 << 20,
       XNU_DESKTOP_RAM = X86_VIDEO_BASE + X86_VIDEO_SIZE };

// The desktop machine has 1, 2 or 4 GiB. The size of the host block that
// holds it: 1 GiB ends with the display copy, 2 GiB ends at the device
// window (the display copy takes 8 MiB of it), and 4 GiB has its second
// half from physical 4 GiB (x86-mmu.h).
static inline size_t xnu_ram_bytes(unsigned gigabytes)
{
    return gigabytes == 4 ? (size_t)6 << 30 : gigabytes == 2 ? (size_t)2 << 30 : XNU_DESKTOP_RAM;
}
static inline bool xnu_ram_valid(size_t bytes)
{
    return bytes == xnu_ram_bytes(1) || bytes == xnu_ram_bytes(2) || bytes == xnu_ram_bytes(4);
}
// Guest RAM in bytes, for display.
static inline uint64_t xnu_ram_guest(size_t bytes)
{
    return bytes > X86_DEVICE_END ? bytes - (X86_DEVICE_END - X86_DEVICE_BASE) : bytes;
}

// When set before loading: the IOKit matching dictionary (XML) of the root
// volume, in place of the disk's GPT partition. Host-made text only.
extern const char *xnu_root_match;

// Clear both RAM banks and the display copy without touching the PCI hole.
void xnu_clear_ram(X86Memory *);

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
