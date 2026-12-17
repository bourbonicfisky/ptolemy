// SPDX-License-Identifier: GPL-2.0-or-later
#include <assert.h>
#include <string.h>
#define PT_HOST_TEST
#ifdef TEST_IDENTITY
#define PT_SYSTEM_ID {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}
#endif
#include "clock.h"
#include "smbios.h"

static void testLegacyEntry(void) {
  struct Entry2 entry = {"_SM_", 0, 31, 2, 8, 8, 0, {0}, "_DMI_",
                         0, 14, 0, 2, 0x28};
  assert(!validEntry(NULL) && !validEntry(&entry));
  relocateEntry(&entry, 0x80020);
  assert(validEntry(&entry) && entry.address == 0x80020);
  entry.sum++;
  assert(!validEntry(&entry));
  relocateEntry(&entry, 0xfffffff8);
  assert(!validEntry(&entry));
  relocateEntry(&entry, 0x100020);
  assert(validEntry(&entry) && entry.bytes == 14 && entry.count == 2);
  entry.dmiSum++;
  entry.sum--;
  assert(!validEntry(&entry));
  entry.tag[0] = 'X';
  relocateEntry(&entry, 0x100020);
  assert(!validEntry(&entry));
}

int main(void) {
  testLegacyEntry();
  void *record = NULL;
  U cursor = 0;
  assert(nextRecord(NULL, &cursor, NULL, &record) == 0);
  assert(record == &clockRecord && clockRecord.header.count == 1);
  assert(clockRecord.header.header == 72 && clockRecord.header.size == 130);
  assert(clockRecord.header.nameBytes == 26 && clockRecord.header.valueBytes == 8);
  assert(clockRecord.hz == 250025000);
#ifdef TEST_IDENTITY
  assert(cursor == 2 && nextRecord(NULL, &cursor, NULL, &record) == 0);
  assert(record == &identityRecord && identityRecord.header.count == 2);
  assert(identityRecord.header.size == 132 && identityRecord.header.nameBytes == 20);
  assert(identityRecord.header.valueBytes == 16);
  assert(!memcmp(identityRecord.key, L"system-id", 20));
  for (int i = 0; i < 16; i++)
    assert(identityRecord.id[i] == i);
  assert(cursor == 3 && nextRecord(NULL, &cursor, NULL, &record) == 0);
  assert(record == &modelRecord && modelRecord.header.count == 3);
  assert(modelRecord.header.size == 128 && modelRecord.header.nameBytes == 12);
  assert(modelRecord.header.valueBytes == 20);
  assert(!memcmp(modelRecord.model, L"MacPro3,1", 20));
#endif
  assert(cursor == 0);
  cursor = 1;
  assert(!nextRecord(NULL, &cursor, NULL, &record) && record == &clockRecord);
  cursor = 4;
  assert(nextRecord(NULL, &cursor, NULL, &record) != 0);
  assert(nextRecord(NULL, NULL, NULL, &record) != 0);
  assert(nextRecord(NULL, &cursor, NULL, NULL) != 0);
  cursor = 0;
  assert(nextRecord(NULL, &cursor, &cursor, &record) != 0);
  return 0;
}
