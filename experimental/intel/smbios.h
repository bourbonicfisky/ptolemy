// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "efi.h"

// boot.efi can reclassify OVMF runtime pages as conventional memory.
// Keep a copy of the validated entry and its table in reserved pages.
#pragma pack(push, 1)
struct Entry2 {
  B tag[4], sum, length, major, minor;
  unsigned short largest;
  B revision, reserved[5], dmi[5], dmiSum;
  unsigned short bytes;
  I address;
  unsigned short count;
  B bcd;
};
#pragma pack(pop)
_Static_assert(sizeof(struct Entry2) == 31,
               "SMBIOS entry sizes");

static B checksum(const void *data, I size) {
  const B *p = data;
  B sum = 0;
  while (size--)
    sum -= *p++;
  return sum;
}

static int validEntry(const struct Entry2 *entry) {
  if (!entry || entry->length != sizeof(*entry) || !entry->address ||
      !entry->count || entry->bytes < 6 ||
      (U)entry->address + entry->bytes > 0x100000000ULL)
    return 0;
  for (I i = 0; i < 4; i++)
    if (entry->tag[i] != "_SM_"[i])
      return 0;
  for (I i = 0; i < 5; i++)
    if (entry->dmi[i] != "_DMI_"[i])
      return 0;
  return !checksum(entry, sizeof(*entry)) && !checksum(entry->dmi, 15);
}

static void relocateEntry(struct Entry2 *copy, I address) {
  copy->address = address;
  copy->dmiSum = copy->sum = 0;
  copy->dmiSum = checksum(copy->dmi, 15);
  copy->sum = checksum(copy, sizeof(*copy));
}

static int sameGuid(const Guid *a, const Guid *b) {
  for (I i = 0; i < sizeof(Guid); i++)
    if (((const B *)a)[i] != ((const B *)b)[i])
      return 0;
  return 1;
}

static void installLegacySMBIOS(B *system, B *bs) {
  static Guid legacy = {0xeb9d2d31, 0x2d88, 0x11d3,
                        {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};
  struct Config { Guid id; void *data; };
  struct Config *items = *(struct Config **)(system + 112);
  U count = *(U *)(system + 104);
  struct Entry2 *entry = 0;
  for (U i = 0; i < count; i++) {
    if (sameGuid(&items[i].id, &legacy)) {
      entry = items[i].data;
      break;
    }
  }
  if (!validEntry(entry)) {
    logline("EFI: no valid legacy SMBIOS entry\n");
    return;
  }
  U (*allocate)(I, I, U, U *) = *(void **)(bs + 40);
  U (*release)(U, U) = *(void **)(bs + 48);
  U (*publish)(Guid *, void *) = *(void **)(bs + 192);
  U address = 0xffffffffULL;
  U pages = (32 + entry->bytes + 4095) / 4096;
  if (allocate(1, 0, pages, &address)) { // AllocateMaxAddress, EfiReservedMemoryType
    logline("EFI: no reserved SMBIOS pages\n");
    return;
  }
  struct Entry2 *copy = (struct Entry2 *)address;
  *copy = *entry;
  B *dst = (B *)(address + 32);
  const B *src = (const B *)(U)entry->address;
  for (I i = 0; i < entry->bytes; i++)
    dst[i] = src[i];
  relocateEntry(copy, (I)(address + 32));
  if (publish(&legacy, copy)) {
    release(address, pages);
    logline("EFI: SMBIOS publication failed\n");
  } else {
    logline("EFI: reserved legacy SMBIOS copy\n");
  }
}
