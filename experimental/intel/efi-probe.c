#include "display-mode.h"
U entry(void *image, void *table) {
  (void)image;
  Services *bs = *(Services **)((B *)table + 96);
  Graphics *g;
  I pixel = 0x1a87e5, result = 0;
  if (bs->locate(&graphics, 0, (void **)&g) ||
      !select_display(bs, g, PT_WIDTH, PT_HEIGHT) ||
      g->blt(g, &pixel, 0, 0, 0, PT_WIDTH-1, PT_HEIGHT-1, 1, 1, 0) ||
      g->blt(g, &result, 1, PT_WIDTH-1, PT_HEIGHT-1, 0, 0, 1, 1, 0) ||
      (result & 0xffffff) != pixel) {
    logline("FAIL: GOP\n");
  } else {
    logline("PASS: GOP pixel readback\n");
    U n;
    void **handles;
    if (!bs->handles(2, &block, 0, &n, &handles)) {
      for (U i = 0; i < n; ++i) {
        Disk *d;
        if (!bs->handle(handles[i], &block, (void **)&d) && check_disc(d)) {
          logline("PASS: HFS+ volume header\n");
          __asm__ volatile("outl %0,$0xf4" ::"a"(16));
          return 0;
        }
      }
    }
    logline("FAIL: no readable HFS+ optical disc\n");
  }
  __asm__ volatile("outl %0,$0xf4" ::"a"(17));
  return 1;
}
