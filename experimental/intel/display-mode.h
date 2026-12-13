#pragma once
#include "efi.h"

#ifndef PT_WIDTH
#define PT_WIDTH 1024
#define PT_HEIGHT 768
#endif

// Apple's loader expects direct BGR pixels. Confirm the active mode
// after SetMode, including the backing store for any scanline padding.
static int matches_display(GraphicsMode *mode, I width, I height) {
  if (!mode || !mode->info || mode->infoSize < sizeof(ModeInfo) || !mode->base)
    return 0;
  ModeInfo *info = mode->info;
  return info->format == 1 && info->width == width && info->height == height &&
         info->stride >= width && mode->size >= (U)info->stride * height * 4;
}

static int select_display(Services *bs, Graphics *g, I width, I height) {
  if (!g || !g->mode)
    return 0;
  if (matches_display(g->mode, width, height))
    return 1;
  U (*release)(void *) = *(void **)((B *)bs + 72);
  for (I i = 0; i < g->mode->count; ++i) {
    ModeInfo *info = 0;
    U size = 0;
    if (g->query(g, i, &size, &info) || !info)
      continue;
    int match = size >= sizeof(*info) && info->width == width &&
                info->height == height && info->format == 1 && info->stride >= width;
    release(info);
    if (match && !g->set(g, i) && matches_display(g->mode, width, height))
      return 1;
  }
  return 0;
}
