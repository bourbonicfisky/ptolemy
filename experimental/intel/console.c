// Minimal console control for Apple's EFI loader in a disposable OVMF guest.
#include "clock.h"
#ifdef PT_SYSTEM_ID
#include "smbios.h"
#endif
#ifdef PT_X1600
#include "optics/efi-x1600.h"
#endif
#include "display-mode.h"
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
// Snow Leopard looks up GOP on ConsoleOutHandle. OVMF also exposes it
// on separate handles, even when its console has only text protocols.
static void attach_display(Services *bs, void *out) {
  Graphics *g = 0;
  if (!out)
    return;
  if (bs->handle(out, &graphics, (void **)&g)) {
    if (bs->locate(&graphics, 0, (void **)&g) || !g || !g->mode ||
        !g->mode->base || !g->mode->info || g->mode->info->format > 1) {
      logline("No direct GOP framebuffer\n");
      return;
    }
    U (*install)(void **, Guid *, I, void *) = *(void **)((B *)bs + 128);
    if (install(&out, &graphics, 0, g)) {
      logline("Console GOP install failed\n");
      return;
    }
    logline("Console GOP attached\n");
  }
  if (select_display(bs, g, PT_WIDTH, PT_HEIGHT))
    logline("GOP requested mode active\n");
  else if ((PT_WIDTH != 1024 || PT_HEIGHT != 768) && select_display(bs, g, 1024, 768))
    logline("GOP fallback 1024x768\n");
  else
    logline("GOP requested mode unavailable\n");
#ifdef PT_RV_BOOT
  rvDisplay(g);
#endif
}
U mount_disc(Services *bs);
U entry(void *image, void *table) {
  B *bs = *(B **)((B *)table + 96);
  U (*install)(void **, Guid *, I, void *) = *(void **)(bs + 128);
  U (*locate)(Guid *, void *, void **) = *(void **)(bs + 320);
  // With this OVMF map, XNU assigned physical page 0x86 to both a VM
  // map and a driver dictionary. Reserve it before boot.efi takes the map.
  U (*allocate)(I, I, U, U *) = *(void **)(bs + 40);
  U guard = 0x86000;
  U status = allocate(2, 0, 1, &guard); // AllocateAddress, EfiReservedMemoryType
  if (status) {
    logline("Low memory guard failed\n");
    return status;
  }
  logline("Low memory guard active\n");
  attach_display((Services *)bs, *(void **)((B *)table + 56));
#ifdef PT_SYSTEM_ID
  installLegacySMBIOS(table, bs);
#endif
  void *found = 0;
  if (locate(&control, 0, &found) && install(&image, &control, 0, &api))
    return (1ULL << 63) | 3;
  if (locate(&hubGuid, 0, &found) && install(&image, &hubGuid, 0, &hub))
    logline("Data Hub unavailable\n");
#ifdef PT_X1600
  if (!locate(&propertiesGuid, 0, &found) || install(&image, &propertiesGuid, 0, &propertyApi))
    logline("EFI: RV530 property installation failed\n");
#endif
  // Remain resident while ConsoleControl points into this image.
  if (mount_disc((Services *)bs))
    logline("HFS+ mount failed\n");
  return 0;
}
