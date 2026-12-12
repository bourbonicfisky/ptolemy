// Minimal console control for Apple's EFI loader in a disposable OVMF guest.
#include "clock.h"
#include "efi.h"
static Guid control = {0xf42f7782,
                       0x012e,
                       0x4c12,
                       {0x99, 0x56, 0x49, 0xf9, 0x43, 0x04, 0xf7, 0x21}};
static I mode;
static U get(void *self, I *current, B *graphics, B *locked) {
  if (current)
    *current = mode;
  if (graphics)
    *graphics = 1;
  if (locked)
    *locked = 0;
  logline("ConsoleControl.GetMode\n");
  return 0;
}
static U set(void *self, I next) {
  if (next > 1)
    return (1ULL << 63) | 3;
  mode = next;
  logline(next ? "graphics\n" : "text\n");
  return 0;
}
static U lock(void *self, void *password) { return (1ULL << 63) | 3; }
static struct {
  typeof(get) *getMode;
  typeof(set) *setMode;
  typeof(lock) *lockInput;
} api = {get, set, lock};
U mount_disc(Services *bs);
U entry(void *image, void *table) {
  B *bs = *(B **)((B *)table + 96);
  U (*install)(void **, Guid *, I, void *) = *(void **)(bs + 128);
  U (*locate)(Guid *, void *, void **) = *(void **)(bs + 320);
  void *found = 0;
  if (locate(&control, 0, &found) && install(&image, &control, 0, &api))
    return (1ULL << 63) | 3;
  if (locate(&hubGuid, 0, &found) && install(&image, &hubGuid, 0, &hub))
    logline("Data Hub unavailable\n");
  // Remain resident while ConsoleControl points into this image.
  if (mount_disc((Services *)bs))
    logline("HFS+ mount failed\n");
  return 0;
}
