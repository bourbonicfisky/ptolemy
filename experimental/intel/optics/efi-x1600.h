// SPDX-License-Identifier: GPL-2.0-or-later
// One read-only Device Path Property Database for the diagnostic Q35 slot.
#pragma once
#include "../display-mode.h"

static Guid propertiesGuid = {0x91bd12fe, 0xf6c3, 0x44fb,
                              {0xa5,0xb7,0x51,0x22,0xab,0x30,0x3a,0xe0}};
static B properties[1536];
#ifdef PT_RV_BOOT
#include "rv-panel.h"
#endif

#include "rv-properties.h"
static U buildProperties(void) {
  return rv_properties(properties);
}
static U getProperties(void *self, B *out, U *size) {
  if (!size) return (1ULL << 63) | 2;
  U available = *size;
  *size = buildProperties();
  if (!out || available < *size) return (1ULL << 63) | 5;
  for (U n = 0; n < *size; n++) out[n] = properties[n];
  logline("EFI: RV530 display properties delivered\n");
  return 0;
}
static U noProperty(void) { return (1ULL << 63) | 3; }
static struct {
  U revision;
  void *get, *set, *remove, *buffer;
} propertyApi = {0x10000, noProperty, noProperty, noProperty, getProperties};


#ifdef PT_RV_BOOT
// The controller derives its mode limits from firmware PLL dividers.
// 27 MHz reference, divide by two, feedback multipliers 36 and 30.
// These are virtual board settings, independent of host GPU frequency.
enum { rvSystemPLL = (36 - 1) << 5, rvMemoryPLL = (30 - 1) << 5 };
static void rvClocks(volatile I *regs) {
  I saved = regs[2];
  regs[2] = 0x80;
  regs[3] = rvSystemPLL;
  regs[2] = 0x84;
  regs[3] = rvMemoryPLL;
  regs[2] = saved;
}
#endif

#if defined(PT_RV_BOOT) && !defined(PT_HOST_TEST)
static I rvConfig(I offset) {
  I value;
  __asm__ volatile("outl %0,%%dx" : : "a"(0x80001800u + offset), "d"(0xcf8));
  __asm__ volatile("inl %%dx,%0" : "=a"(value) : "d"(0xcfc));
  return value;
}

static void rvDisplay(Graphics *g) {
  const PtPanelMode *m = pt_panel(PT_WIDTH);
  if (!m || m->height != PT_HEIGHT || !matches_display(g->mode, m->width, m->height) ||
      g->mode->info->stride != m->width ||
      rvConfig(0) != 0x71c51002 || !(rvConfig(4) & 2))
    return;
  U base = rvConfig(0x10) & ~15u;
  U regs = rvConfig(0x18) & ~15u;
  if (!base || !regs) return;
  volatile I *r = (volatile I *)regs;
  r[0xb00/4] = 0;
  rvClocks(r);
  I hstart = m->htotal - m->hfront, vstart = m->vtotal - m->vfront;
  r[0x6000/4] = m->htotal - 1;
  r[0x6004/4] = ((hstart - m->width) << 16) | hstart;
  r[0x6008/4] = m->hsync << 16;
  r[0x6020/4] = m->vtotal - 1;
  r[0x6024/4] = ((vstart - m->height) << 16) | vstart;
  r[0x6028/4] = m->vsync << 16;
  r[0x6584/4] = (m->width << 16) | m->height;
  r[0x6104/4] = 2;
  r[0x6110/4] = (I)base + 0x8000;
  r[0x6120/4] = m->width;
  r[0x6134/4] = m->width;
  r[0x6138/4] = m->height;
  r[0x6100/4] = 1;
  r[0x6080/4] = 1;
  g->mode->base = base + 0x8000;
  g->mode->size = m->width * m->height * 4;
  logline("EFI: Optics boot framebuffer selected\n");
}
#endif
