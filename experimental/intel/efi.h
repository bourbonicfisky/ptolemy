#pragma once
// Freestanding x64 UEFI smoke test. Offsets are for the 64-bit UEFI ABI.
typedef unsigned long long U;
typedef unsigned int I;
typedef unsigned char B;
typedef struct {
  I a;
  unsigned short b, c;
  B d[8];
} Guid;
static __attribute__((unused)) Guid graphics = {
    0x9042a9de,
    0x23dc,
    0x4a38,
    {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};
static Guid block = {
    0x964e5b21, 0x6459, 0x11d2, {0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
typedef struct {
  B reserved[152];
  U (*handle)(void *, Guid *, void **);
  B gap[152];
  U (*handles)(I, Guid *, void *, U *, void ***);
  U (*locate)(Guid *, void *, void **);
} Services;
typedef struct {
  I version, width, height, format, masks[4], stride;
} ModeInfo;
typedef struct {
  I count, current;
  ModeInfo *info;
  U infoSize, base, size;
} GraphicsMode;
typedef struct {
  U (*query)(void *, I, U *, ModeInfo **);
  U (*set)(void *, I);
  U (*blt)(void *, I *, I, U, U, U, U, U, U, U);
  GraphicsMode *mode;
} Graphics;
typedef struct {
  U rev;
  struct {
    I id;
    B removable, present, logical, readonly, cache;
    I size;
  } *media;
  void *reset;
  U (*read)(void *, I, U, U, void *);
} Disk;
static B sector[2048] __attribute__((aligned(4096)));
#ifdef PT_HOST_TEST
static void logline(const char *s) { (void)s; }
#else
static void logline(const char *s) {
  while (*s)
    __asm__ volatile("outb %0,$0xe9" ::"a"(*s++));
}
#endif
static I big32(B *p) {
  return ((I)p[0] << 24) | ((I)p[1] << 16) | ((I)p[2] << 8) | p[3];
}
static I volumeStart;
static __attribute__((unused)) int check_disc(Disk *d) {
  if (!d->media->present || !d->media->readonly || d->media->size != 2048)
    return 0;
  volumeStart = 0;
  I id = d->media->id;
  // Some installer images contain just the volume, with no partition map.
  if (!d->read(d, id, 0, 2048, sector) && big32(sector + 1024) == 0x482b0004) {
    logline("Media: unpartitioned\n");
    return 1;
  }
  for (I i = 1; i <= 32; i++) {
    if (d->read(d, id, i, 2048, sector) || sector[0] != 'P' || sector[1] != 'M')
      break;
    if (big32(sector + 48) != 0x4170706c || big32(sector + 52) != 0x655f4846 ||
        sector[56] != 'S' || sector[57] != 0)
      continue; // Apple_HFS
    I start = big32(sector + 8);
    if (d->read(d, id, start, 2048, sector))
      return 0;
    volumeStart = start;
    logline("Media: Apple partition map\n");
    return big32(sector + 1024) == 0x482b0004; // H+, version 4
  }
  return 0;
}
