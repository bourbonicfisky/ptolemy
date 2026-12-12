// Read-only EFI adapter for trusted Snow Leopard media.
// Lookup by ASCII path in the catalog leaves. Data forks only.
#include "efi.h"
typedef unsigned short W;
#define ERR(n) ((1ULL << 63) | (n))
static Guid fs = {
    0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static Disk *device;
static B volumeHeader[512];
static I blockBytes, nodeBytes;
static B *catalog;
static U catalogBytes;
static I be16(B *p) { return (I)p[0] * 256 + p[1]; }
static U be64(B *p) { return ((U)big32(p) << 32) | big32(p + 4); }
static void copy(B *out, const B *in, U n) {
  while (n--)
    *out++ = *in++;
}
static B *overflow;
static U overflowBytes;
static I overflowNode;
// HFSPlusExtentKey is keyed by fork type, CNID, and logical allocation block.
static B *moreExtents(I id, I logical) {
  if (!id || !overflowNode)
    return 0;
  for (U at = overflowNode; at + overflowNode <= overflowBytes;
       at += overflowNode) {
    B *node = overflow + at;
    if (node[8] != 255)
      continue;
    I count = be16(node + 10);
    if (count > overflowNode / 2)
      return 0;
    for (I j = 1; j <= count; j++) {
      I off = be16(node + overflowNode - 2 * j);
      if (off < 14 || off + 76 > overflowNode)
        continue;
      B *key = node + off;
      if (be16(key) == 10 && key[2] == 0 && big32(key + 4) == id &&
          big32(key + 8) == logical)
        return key + 12;
    }
  }
  return 0;
}
// Firmware pool addresses and fat-binary slices are often unaligned.
static B bounce[65536] __attribute__((aligned(4096)));
static U readFork(B *fork, U pos, U len, B *out, I id) {
  if (pos > be64(fork) || len > be64(fork) - pos)
    return ERR(7);
  I logical = 0;
  B *extents = fork + 16;
  for (I group = 0; group < 1024 && len; group++) {
    I previous = logical;
    for (I i = 0; i < 64 && len; i += 8) {
      I blocks = big32(extents + i + 4);
      if (!blocks || blocks > 0xffffffffU - logical)
        return ERR(7);
      logical += blocks;
      U span = (U)blocks * blockBytes;
      if (pos >= span) {
        pos -= span;
        continue;
      }
      U base = (U)volumeStart * 2048 + (U)big32(extents + i) * blockBytes;
      while (pos < span && len) {
        U offset = (base + pos) % 2048, n = 2048 - offset;
        // The scratch sector is 2 KiB even on a 512-byte logical disk.
        U lba = (base + pos - offset) / device->media->size;
        if (!offset && len >= 2048 && span - pos >= 2048) {
          n = len < span - pos ? len : span - pos;
          if (n > 65536)
            n = 65536;
          n &= ~2047ULL;
          B *target = ((U)out & 4095) ? bounce : out;
          if (device->read(device, device->media->id, lba, n, target)) {
            logline("HFS+ batch read failure\n");
            return ERR(7);
          }
          if (target != out) copy(out, target, n);
          out += n;
          pos += n;
          len -= n;
          continue;
        }
        if (n > len)
          n = len;
        if (n > span - pos)
          n = span - pos;
        if (device->read(device, device->media->id, lba, 2048, sector)) {
          logline("HFS+ sector read failure\n");
          return ERR(7);
        }
        copy(out, sector + offset, n);
        out += n;
        pos += n;
        len -= n;
      }
      pos = 0;
    }
    if (!len)
      break;
    if (logical == previous || !(extents = moreExtents(id, logical)))
      return ERR(7);
  }
  return len ? ERR(7) : 0;
}
static I lower(I c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static B *lookup(I parent, W *name, I n) {
  for (U at = nodeBytes; at + nodeBytes <= catalogBytes; at += nodeBytes) {
    B *node = catalog + at;
    if (node[8] != 255)
      continue;
    I count = be16(node + 10);
    if (count > nodeBytes / 2)
      continue;
    for (I j = 1; j <= count; j++) {
      I off = be16(node + nodeBytes - 2 * j);
      if (off + 8 + 2 * n + 88 > nodeBytes)
        continue;
      B *k = node + off;
      if (big32(k + 2) != parent || be16(k + 6) != n || be16(k) != 6 + n * 2)
        continue;
      I t = 0;
      while (t < n && lower(name[t]) == lower(be16(k + 8 + t * 2)))
        t++;
      if (t != n)
        continue;
      B *r = k + 8 + n * 2;
      if (be16(r) == 1 || (be16(r) == 2 && r + 168 <= node + nodeBytes))
        return r;
    }
  }
  return 0;
}
typedef struct File {
  U revision;
  void *fn[10];
  I id, modified;
  B *fork;
  U pos, size, skip;
  W name[256];
} File;
static File pool[48];
static U openFile(File *, File **, W *, U, U);
static U closeFile(File *f) {
  f->id = 0;
  return 0;
}
static U unsupported(void) { return ERR(3); }
static U readFile(File *f, U *n, B *out) {
  if (!f->fork) {
    *n = 0;
    return 0;
  }
  if (*n > f->size - f->pos)
    *n = f->size - f->pos;
  U status = readFork(f->fork, f->skip + f->pos, *n, out, f->id);
  if (!status)
    f->pos += *n;
  return status;
}
static U tell(File *f, U *p) {
  *p = f->pos;
  return 0;
}
static U seek(File *f, U p) {
  if (p == ~0ULL)
    p = f->size;
  if (p > f->size)
    return ERR(2);
  f->pos = p;
  return 0;
}
static U info(File *f, Guid *g, U *len, B *buf) {
  if (g->a != 0x09576e92)
    return ERR(3);
  I n = 0;
  while (f->name[n])
    n++;
  U need = 80 + 2 * (n + 1), cap = *len;
  *len = need;
  if (cap < need)
    return ERR(5);
  for (U i = 0; i < need; i++)
    buf[i] = 0;
  U *v = (U *)buf;
  v[0] = need;
  v[1] = v[2] = f->size;
  v[9] = f->fork ? 1 : 17;
  // HFS+ dates count UTC seconds from 1904. Only the modification time is
  // exposed.
  I days = f->modified / 86400, y = 1904, m = 0;
  for (;; y++) {
    I yearDays = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 366 : 365;
    if (days < yearDays)
      break;
    days -= yearDays;
  }
  B months[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))
    months[1]++;
  while (days >= months[m]) {
    days -= months[m];
    m++;
  }
  *(W *)(buf + 56) = y;
  buf[58] = m + 1;
  buf[59] = days + 1;
  buf[60] = f->modified / 3600 % 24;
  buf[61] = f->modified / 60 % 60;
  buf[62] = f->modified % 60;
  copy(buf + 80, (B *)f->name, need - 80);
  return 0;
}
static U create(File **out, I id, B *fork, W *name, I n, I modified) {
  static void *fn[] = {openFile,    closeFile,  unsupported, readFile,
                       unsupported, tell,       seek,        info,
                       unsupported, unsupported};
  for (I i = 0; i < 48; i++)
    if (!pool[i].id) {
      File *f = pool + i;
      f->revision = 0x10000;
      copy((B *)f->fn, (B *)fn, sizeof(fn));
      f->modified = modified;
      f->id = id;
      f->fork = fork;
      f->pos = f->skip = 0;
      f->size = fork ? be64(fork) : 0;
      copy((B *)f->name, (B *)name, n * 2);
      f->name[n] = 0;
      // Stock OVMF expects PE/COFF. Expose only the x64 slice of Apple's EFI
      // fat file.
      if (fork && n == 8 && name[4] == '.' && lower(name[5]) == 'e' &&
          lower(name[6]) == 'f' && lower(name[7]) == 'i') {
        I header[12];
        if (!readFork(fork, 0, 48, (B *)header, id) && header[0] == 0xef1fab9 &&
            header[1] == 2) {
          for (I j = 2; j <= 7; j += 5)
            if (header[j] == 0x1000007 &&
                (U)header[j + 2] + header[j + 3] <= f->size) {
              f->skip = header[j + 2];
              f->size = header[j + 3];
              logline("EFI x64 slice\n");
              break;
            }
        }
      }
      *out = f;
      return 0;
    }
  return ERR(9);
}
static U openFile(File *dir, File **out, W *path, U mode, U attr) {
  if (mode != 1)
    return ERR(8);
  I id = *path == '\\' ? 2 : dir->id, n = 0;
  W *name = path;
  B *fork = 0;
  I modified = dir->modified;
  while (*path) {
    if (*path == '\\' || *path == '/') {
      path++;
      continue;
    }
    name = path;
    n = 0;
    while (*path && *path != '\\' && *path != '/') {
      path++;
      if (++n > 255)
        return ERR(14);
    }
    if (n == 1 && *name == '.')
      continue;
    B *r = lookup(id, name, n);
    if (!r)
      return ERR(14);
    modified = big32(r + 16);
    id = big32(r + 8);
    fork = be16(r) == 2 ? r + 88 : 0;
  }
  if (fork) {
    for (I i = 0; i < n; i++) {
      char s[] = {(char)name[i], 0};
      logline(s);
    }
    logline("\n");
  }
  return create(out, id, fork, name, n, modified);
}
static U root(void *self, File **out) {
  return create(out, 2, 0, L"", 0, big32(volumeHeader + 20));
}
static struct {
  U version;
  void *open;
} protocol = {0x10000, root};
static int check_volume(Disk *disk) {
#ifdef PT_INSTALLED
  // OVMF exposes a GPT partition as a separate block device. Offsets
  // are relative to that partition. Never interpret the whole disk as HFS+.
  if (!disk->media->present || !disk->media->logical ||
      disk->media->size != 512 || disk->media->readonly)
    return 0;
  if (disk->read(disk, disk->media->id, 0, sizeof(sector), sector) ||
      big32(sector + 1024) != 0x482b0004)
    return 0;
  volumeStart = 0;
  logline("Media: HFS+ disk partition\n");
  return 1;
#else
  return check_disc(disk);
#endif
}

U mount_disc(Services *bs) {
  U (*alloc)(I, U, void **) = *(void **)((B *)bs + 64);
  U (*install)(void **, Guid *, I, void *) = *(void **)((B *)bs + 128);
  U n;
  void **handles;
  if (bs->handles(2, &block, 0, &n, &handles))
    return ERR(14);
  for (U i = 0; i < n; i++) {
    if (bs->handle(handles[i], &block, (void **)&device) || !check_volume(device))
      continue;
    copy(volumeHeader, sector + 1024, 512);
    blockBytes = big32(sector + 1024 + 40);
    B fork[80];
    copy(fork, sector + 1024 + 272, 80);
    catalogBytes = be64(fork);
    if (blockBytes < 2048 || blockBytes > 1048576 || catalogBytes < 512 ||
        catalogBytes > 128ULL * 1024 * 1024)
      return ERR(3);
    overflowBytes = be64(volumeHeader + 192);
    if (overflowBytes) {
      if (overflowBytes < 512 || overflowBytes > 33554432 ||
          alloc(4, overflowBytes, (void **)&overflow) ||
          readFork(volumeHeader + 192, 0, overflowBytes, overflow, 0))
        return ERR(7);
      overflowNode = be16(overflow + 32);
      if (overflowNode < 512 || overflowNode > overflowBytes)
        return ERR(3);
    }
    if (alloc(4, catalogBytes, (void **)&catalog) ||
        readFork(fork, 0, catalogBytes, catalog, 4))
      return ERR(7);
    nodeBytes = be16(catalog + 32);
    if (nodeBytes < 512 || nodeBytes > catalogBytes)
      return ERR(3);
    logline("HFS+ catalog loaded\n");
    return install(handles + i, &fs, 0, &protocol);
  }
  return ERR(14);
}
