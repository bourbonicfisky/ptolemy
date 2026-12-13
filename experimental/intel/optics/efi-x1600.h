// SPDX-License-Identifier: GPL-2.0-or-later
// One read-only Device Path Property Database for the diagnostic Q35 slot.
#pragma once
#include "../display-mode.h"

static Guid propertiesGuid = {0x91bd12fe, 0xf6c3, 0x44fb,
                              {0xa5,0xb7,0x51,0x22,0xab,0x30,0x3a,0xe0}};
static B properties[1536];
#ifdef PT_RV_BOOT
// Digital 1024x768 panel. Preferred DTD uses 65 MHz, 1344 x 806 total.
static const B panel[128] = {
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x42, 0x8c, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x13, 0x01, 0x03, 0x80, 0x22, 0x1a, 0x78, 0x0a, 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26,
    0x0f, 0x50, 0x54, 0x00, 0x08, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88,
    0x36, 0x00, 0x52, 0xfd, 0x10, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x50, 0x74, 0x6f,
    0x6c, 0x65, 0x6d, 0x79, 0x20, 0x4c, 0x43, 0x44, 0x0a, 0x20, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x3a,
    0x3e, 0x2e, 0x34, 0x08, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0x10,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x37,
};
#endif

static B *put32(B *p, I value) {
  for (I n = 0; n < 4; n++)
    *p++ = value >> (8 * n);
  return p;
}
static B *property(B *p, const char *key, const char *value, I size) {
  B *length = p;
  p += 4;
  do {
    *p++ = *key;
    *p++ = 0;
  } while (*key++);
  put32(length, p - length);
  p = put32(p, 4 + size);
  while (size--)
    *p++ = *value++;
  return p;
}
static U buildProperties(void) {
  // PciRoot(0)/Pci(3,0), the same slot reserved by boot-snow.sh.
  static const B path[] = {2,1,12,0,0xd0,0x41,3,0x0a,0,0,0,0,
                           1,1,6,0,0,3,0x7f,0xff,4,0};
  B *p = properties + 20;
  for (I n = 0; n < sizeof path; n++) *p++ = path[n];
#define PROP(k,v) p = property(p,k,v,sizeof(v))
  // ATIFramebuffer reads a 128-byte platform record before enabling
  // hardware. Select board configuration zero from its Wormy tables.
  static const char board[128] = {0};
  p = property(p, "ATY,PlatformInfo", board, sizeof board);
  PROP("model", "Ptolemy RV530");
  PROP("device_type", "ATY,WormyParent");
  PROP("@0,name", "ATY,Wormy");
  PROP("@0,compatible", "ATY,Wormy");
  PROP("@0,device_type", "display");
  PROP("@1,name", "ATY,Wormy");
  PROP("@1,compatible", "ATY,Wormy");
  PROP("@1,device_type", "display");
#ifdef PT_RV_BOOT
  PROP("@0,AAPL,boot-display", "\1\0\0");
  PROP("@0,display-type", "LCD");
  PROP("@0,connector-type", "\2\0\0");
  p = property(p, "@0,override-no-connect", (const char *)panel, sizeof panel);
  p = property(p, "@0,override-no-edid", (const char *)panel, sizeof panel);
  PROP("VRAM,totalsize", "\0\0\0\4");
#endif
#undef PROP
  put32(properties, p - properties);
  put32(properties + 4, 1);
  put32(properties + 8, 1);
  put32(properties + 12, p - properties - 12);
#ifdef PT_RV_BOOT
  put32(properties + 16, 15);
#else
  put32(properties + 16, 9);
#endif
  return p - properties;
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
  if (!matches_display(g->mode, 1024, 768) || g->mode->info->stride != 1024 ||
      rvConfig(0) != 0x71c51002 || !(rvConfig(4) & 2))
    return;
  U base = rvConfig(0x10) & ~15u;
  U regs = rvConfig(0x18) & ~15u;
  if (!base || !regs) return;
  volatile I *r = (volatile I *)regs;
  r[0xb00/4] = 0;
  rvClocks(r);
  r[0x6000/4] = 1343;
  r[0x6004/4] = (296u << 16) | 1320;
  r[0x6008/4] = 136u << 16;
  r[0x6020/4] = 805;
  r[0x6024/4] = (35u << 16) | 803;
  r[0x6028/4] = 6u << 16;
  r[0x6584/4] = (1024u << 16) | 768;
  r[0x6104/4] = 2;
  r[0x6110/4] = (I)base + 0x8000;
  r[0x6120/4] = 1024;
  r[0x6134/4] = 1024;
  r[0x6138/4] = 768;
  r[0x6100/4] = 1;
  r[0x6080/4] = 1;
  g->mode->base = base + 0x8000;
  g->mode->size = 1024 * 768 * 4;
  logline("EFI: Optics boot framebuffer selected\n");
}
#endif
