// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// One fixed panel per boot. Pitch uniquely identifies each supported mode.
typedef struct {
    unsigned width, height, htotal, vtotal, hfront, hsync, vfront, vsync, khz, flags;
} PtPanelMode;

static const PtPanelMode pt_panels[] = {
    {1024, 768, 1344, 806, 24, 136, 3, 6, 65000, 0x18},
    {1280, 800, 1680, 831, 72, 128, 3, 6, 83500, 0x1c},
    {1600, 900, 1800, 1000, 24, 80, 1, 3, 108000, 0x1e},
    {1920, 1080, 2200, 1125, 88, 44, 4, 5, 148500, 0x1e},
};

static inline const PtPanelMode *pt_panel(unsigned pitch)
{
    for (unsigned i = 0; i < sizeof pt_panels / sizeof *pt_panels; i++)
        if (pitch == pt_panels[i].width)
            return &pt_panels[i];
    return 0;
}
