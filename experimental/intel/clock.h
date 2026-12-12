#pragma once
#include "efi.h"
// Single read-only Data Hub record for the Apple /efi/platform clock.
static Guid hubGuid = {
    0xae80d021, 0x618e, 0x11d4, {0xbc, 0xd7, 0, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
#pragma pack(push, 1)
// QEMU TCG reports a 4x ratio. At exactly 1 GHz XNU 1456.1.25 computes
// 0x100000000 ticks-to-ns and uses only its low 32 bits. The x64 commpage
// also needs a TSC above SLOW_TSC_THRESHOLD (1000067800 Hz). Use +100 ppm.
static struct ClockRecord {
  unsigned short version, header;
  I size;
  Guid type, producer;
  U category;
  B time[16];
  U count;
  B subclass[16];
  I nameBytes, valueBytes;
  unsigned short key[13];
  U hz;
} clockRecord = {
    0x100,
    72,
    sizeof(struct ClockRecord),
    {0x26fdeb7e, 0xb8af, 0x4ccf, {0xaa, 0x97, 2, 0x63, 0x3c, 0xe4, 0x8c, 0xa7}},
    {0x64517cc8,
     0x6561,
     0x4051,
     {0xb0, 0x3c, 0x59, 0x64, 0xb6, 0x0f, 0x4c, 0x7a}},
    4,
    {0},
    1,
    {0},
    sizeof(L"FSBFrequency"),
    8,
    L"FSBFrequency",
    250025000};
#pragma pack(pop)
static U nextRecord(void *self, U *cursor, void *filter, void **record) {
  if (!cursor || !record || *cursor > 1 || filter)
    return (1ULL << 63) | 14;
  *cursor = 0;
  *record = &clockRecord;
  logline("DataHub: FSBFrequency\n");
  return 0;
}
static U unusedHub(void) { return (1ULL << 63) | 3; }
static void *hub[] = {unusedHub, nextRecord, unusedHub, unusedHub};
