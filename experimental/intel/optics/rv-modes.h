// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// One fixed panel per boot. Pitch uniquely identifies each supported mode.
typedef struct {
    unsigned width, height, htotal, vtotal, hfront, hsync, vfront, vsync, khz, flags;
} PtPanelMode;

static const PtPanelMode pt_panels[] = {
    {1024, 768, 1344, 806, 24, 136, 3, 6, 65000, 0x18},
    {1280, 800, 1680, 831, 72, 128, 3, 6, 83500, 0x1c},
    {1440, 900, 1904, 934, 80, 152, 3, 6, 106500, 0x1c},
    {1600, 900, 1800, 1000, 24, 80, 1, 3, 108000, 0x1e},
    {1680, 1050, 2240, 1089, 104, 176, 3, 6, 146250, 0x1c},
    {1920, 1080, 2200, 1125, 88, 44, 4, 5, 148500, 0x1e},
};

static inline const PtPanelMode *pt_panel(unsigned pitch)
{
    for (unsigned i = 0; i < sizeof pt_panels / sizeof *pt_panels; i++)
        if (pitch == pt_panels[i].width)
            return &pt_panels[i];
    return 0;
}

// Live modes are negotiated with CoreGraphics. Several share a pitch.
// Their bit positions are part of the guest tools protocol.
static const struct { unsigned width,height; } snow_live_modes[] = {
    {800,600},{1024,768},{1280,720},{1280,800},{1280,960},{1280,1024},
    {1344,1008},{1360,768},{1440,900},{1600,900},{1680,1050},{1920,1080}
};
#define SNOW_MODE_COUNT (sizeof snow_live_modes / sizeof *snow_live_modes)

static inline int snow_nearest_mode(unsigned mask,double width,double height)
{
    if (width<=0 || height<=0) return -1;
    double best=0;
    int choice=-1;
    for (unsigned i=0;i<SNOW_MODE_COUNT;i++) {
        if (!(mask&(1u<<i))) continue;
        double x=snow_live_modes[i].width/width-1, y=snow_live_modes[i].height/height-1;
        double score=x*x+y*y+(x-y)*(x-y);
        if (choice<0 || score<best) { choice=i; best=score; }
    }
    return choice;
}
