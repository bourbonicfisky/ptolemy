// Host regression test for EFI fork reads. No firmware or guest required.
#define PT_HOST_TEST
#include <assert.h>
#include <string.h>
#include "hfs.c"

static B data[32768];

static U read_blocks(void *context, I id, U lba, U length, void *out) {
  Disk *disk = context;
  U start = lba * disk->media->size;
  assert(id == disk->media->id && length % disk->media->size == 0);
  assert(start + length <= sizeof(data));
  memcpy(out, data + start, length);
  return 0;
}

int main(void) {
  for (U i = 0; i < sizeof(data); i++)
    data[i] = (i * 37 + i / 512) % 251;
  // Two noncontiguous 4 KiB extents at allocation blocks 1 and 4.
  B fork[80] = {[6] = 32, [19] = 1, [23] = 1, [27] = 4, [31] = 1};
  B expected[8192], buffer[8193];
  Disk disk = {.read = read_blocks};
  __typeof__(*disk.media) media = {.id = 23};
  disk.media = &media;
  device = &disk;
  blockBytes = 4096;
  for (I size = 512; size <= 2048; size *= 4) {
    media.size = size;
    volumeStart = size == 512 ? 0 : 2;
    memcpy(expected, data + volumeStart * 2048 + 4096, 4096);
    memcpy(expected + 4096, data + volumeStart * 2048 + 16384, 4096);
    for (I pos = 0; pos < 8192; pos += 127) {
      U len = 8192 - pos;
      memset(buffer, 0, sizeof(buffer));
      assert(!readFork(fork, pos, len, buffer + 1, 0));
      assert(!memcmp(buffer + 1, expected + pos, len));
    }
    assert(readFork(fork, 8191, 2, buffer, 0) == ERR(7));
  }
}
