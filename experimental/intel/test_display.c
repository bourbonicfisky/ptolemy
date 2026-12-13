// Host GOP selection checks with a simulated EFI mode table.
#define PT_HOST_TEST
#include <assert.h>
#include <string.h>
#include "display-mode.h"

static ModeInfo modes[] = {
  {.width=1024, .height=768, .format=1, .stride=1024},
  {.width=1920, .height=1080, .format=0, .stride=1920},
  {.width=1920, .height=1080, .format=1, .stride=1900},
  {.width=1920, .height=1080, .format=1, .stride=2048}
};
static I queries, releases, sets;
static int reject, stale, short_buffer;

static U release(void *info) {
  assert(info);
  releases++;
  return 0;
}
static U query(void *self, I i, U *size, ModeInfo **info) {
  assert(i < 4);
  *info = &modes[i];
  *size = sizeof(ModeInfo);
  queries++;
  return 0;
}
static U set(void *self, I i) {
  assert(i == 0 || i == 3);
  GraphicsMode *m = ((Graphics *)self)->mode;
  sets++;
  if (reject || stale)
    return reject;
  m->current = i;
  m->info = &modes[i];
  m->size = (U)m->info->stride * m->info->height * 4 - short_buffer;
  return 0;
}
int main(void) {
  Services bs = {0};
  U (*fn)(void *) = release;
  memcpy((B *)&bs + 72, &fn, sizeof(fn));
  GraphicsMode mode = {.count=4, .base=0xc0000000, .infoSize=sizeof(ModeInfo)};
  Graphics g = {.mode=&mode, .query=query, .set=set};
  assert(select_display(&bs, &g, 1024, 768));
  assert(select_display(&bs, &g, 1024, 768) && sets == 1);
  assert(!select_display(&bs, &g, 1280, 720));
  reject = 1;
  assert(!select_display(&bs, &g, 1920, 1080));
  reject = 0;
  stale = 1;
  assert(!select_display(&bs, &g, 1920, 1080));
  stale = 0;
  short_buffer = 1;
  assert(!select_display(&bs, &g, 1920, 1080));
  short_buffer = 0;
  assert(select_display(&bs, &g, 1024, 768));
  assert(select_display(&bs, &g, 1920, 1080) && mode.current == 3);
  assert(queries == releases);
}
