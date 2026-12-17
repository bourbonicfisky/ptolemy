#pragma once
#include "efi.h"
// Read-only Data Hub records for Apple /efi/platform properties.
static Guid hubGuid = {
    0xae80d021, 0x618e, 0x11d4, {0xbc, 0xd7, 0, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
#pragma pack(push, 1)
struct HubHeader {
  unsigned short version, header;
  I size;
  Guid type, producer;
  U category;
  B time[16];
  U count;
  B subclass[16];
  I nameBytes, valueBytes;
};
_Static_assert(sizeof(struct HubHeader) == 96, "EFI Data Hub header layout");

#define PT_HEADER(T, seq, key, field)                                         \
  {0x100, 72, sizeof(struct T),                                               \
   {0x26fdeb7e, 0xb8af, 0x4ccf, {0xaa, 0x97, 2, 0x63, 0x3c, 0xe4, 0x8c, 0xa7}}, \
   {0x64517cc8, 0x6561, 0x4051, {0xb0, 0x3c, 0x59, 0x64, 0xb6, 0xf, 0x4c, 0x7a}}, \
   4, {0}, seq, {0}, sizeof(key), sizeof(((struct T *)0)->field)}

// QEMU TCG reports a 4x ratio. At exactly 1 GHz XNU 1456.1.25 computes
// 0x100000000 ticks-to-ns and uses only its low 32 bits. The x64 commpage
// also needs a TSC above SLOW_TSC_THRESHOLD (1000067800 Hz). Use +100 ppm.
static struct ClockRecord {
  struct HubHeader header;
  unsigned short key[13];
  U hz;
} clockRecord = {PT_HEADER(ClockRecord, 1, L"FSBFrequency", hz),
                 L"FSBFrequency", 250025000};
#ifdef PT_SYSTEM_ID
static struct IdentityRecord {
  struct HubHeader header;
  unsigned short key[10];
  B id[16];
} identityRecord = {PT_HEADER(IdentityRecord, 2, L"system-id", id),
                    L"system-id", PT_SYSTEM_ID};
static struct ModelRecord {
  struct HubHeader header;
  unsigned short key[6], model[10];
} modelRecord = {PT_HEADER(ModelRecord, 3, L"Model", model),
                 L"Model", L"MacPro3,1"};
#endif
#undef PT_HEADER
#pragma pack(pop)

static U nextRecord(void *self, U *cursor, void *filter, void **record) {
  static void *records[] = {
      &clockRecord,
#ifdef PT_SYSTEM_ID
      &identityRecord, &modelRecord,
#endif
  };
  const U total = sizeof(records) / sizeof(records[0]);
  if (!cursor || !record || filter || *cursor > total)
    return (1ULL << 63) | 14;
  U index = *cursor ? *cursor - 1 : 0;
  *record = records[index];
  *cursor = index + 1 == total ? 0 : index + 2;
  logline(index == 0 ? "DataHub: FSBFrequency\n" :
          index == 1 ? "DataHub: system-id\n" : "DataHub: Model\n");
  return 0;
}
static U unusedHub(void) { return (1ULL << 63) | 3; }
static void *hub[] = {unusedHub, nextRecord, unusedHub, unusedHub};
