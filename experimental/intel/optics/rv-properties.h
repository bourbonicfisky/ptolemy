// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
static unsigned char *rv_put32(unsigned char *p, unsigned value) {
  for (unsigned n = 0; n < 4; n++)
    *p++ = value >> (8 * n);
  return p;
}
static unsigned char *rv_property(unsigned char *p, const char *key, const char *value, unsigned size) {
  unsigned char *length = p;
  p += 4;
  do {
    *p++ = *key;
    *p++ = 0;
  } while (*key++);
  rv_put32(length, p - length);
  p = rv_put32(p, 4 + size);
  while (size--)
    *p++ = *value++;
  return p;
}
static unsigned rv_properties(unsigned char properties[1536]) {
  // PciRoot(0)/Pci(3,0), the same slot reserved by boot-snow.sh.
  static const unsigned char path[] = {2,1,12,0,0xd0,0x41,3,0x0a,0,0,0,0,
                           1,1,6,0,0,3,0x7f,0xff,4,0};
  unsigned char *p = properties + 20;
  for (unsigned n = 0; n < sizeof path; n++) *p++ = path[n];
#define PROP(k,v) p = rv_property(p,k,v,sizeof(v))
  // ATIFramebuffer reads a 128-byte platform record before enabling
  // hardware. Select board configuration zero from its Wormy tables.
  static const char board[128] = {0};
  p = rv_property(p, "ATY,PlatformInfo", board, sizeof board);
  PROP("model", "Ptolemy RV530");
  PROP("device_type", "ATY,WormyParent");
  PROP("@0,name", "ATY,Wormy");
  PROP("@0,compatible", "ATY,Wormy");
  PROP("@0,device_type", "display");
  PROP("@1,name", "ATY,Wormy");
  PROP("@1,compatible", "ATY,Wormy");
  PROP("@1,device_type", "display");
#ifdef PT_RV_BOOT
  selectPanel();
  PROP("@0,AAPL,boot-display", "\1\0\0");
  PROP("@0,display-type", "LCD");
  PROP("@0,connector-type", "\2\0\0");
  p = rv_property(p, "@0,override-no-connect", (const char *)panel, sizeof panel);
  p = rv_property(p, "@0,override-no-edid", (const char *)panel, sizeof panel);
  PROP("VRAM,totalsize", "\0\0\0\4");
#endif
#undef PROP
  rv_put32(properties, p - properties);
  rv_put32(properties + 4, 1);
  rv_put32(properties + 8, 1);
  rv_put32(properties + 12, p - properties - 12);
#ifdef PT_RV_BOOT
  rv_put32(properties + 16, 15);
#else
  rv_put32(properties + 16, 9);
#endif
  return p - properties;
}
