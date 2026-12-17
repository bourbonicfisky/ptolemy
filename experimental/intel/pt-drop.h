// Single incoming file on the private helper link. Never unpack or open it.
#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <sys/stat.h>
#include <time.h>

static struct {
    int fd;
    uint32_t seq, total, used, saved;
    char path[PATH_MAX];
    NSString *name;
    CC_SHA256_CTX digest;
    time_t last;
} drop = {.fd = -1};

static void cancelDrop(void) {
    if (drop.fd >= 0) {
        close(drop.fd);
        unlink(drop.path);
        drop.fd = -1;
    }
    [drop.name release];
    drop.name = nil;
}

static int publishDrop(void) {
    NSString *desktop = [NSHomeDirectory() stringByAppendingPathComponent:@"Desktop"];
    NSString *ext = [drop.name pathExtension];
    for (unsigned n = 1; n <= 999; ++n) {
        NSString *name = drop.name;
        if (n > 1) {
            name = [NSString stringWithFormat:@"%@ %u", [name stringByDeletingPathExtension], n];
            if ([ext length]) name = [name stringByAppendingPathExtension:ext];
        }
        NSString *dest = [desktop stringByAppendingPathComponent:name];
        // link is atomic and fails if even a dangling symlink owns the name.
        if (!link(drop.path, [dest fileSystemRepresentation])) return 1;
        if (errno != EEXIST) break;
    }
    return 0;
}

static size_t receiveDrop(struct Message *m, size_t size) {
    uint32_t off = ntohl(m->offset), total = ntohl(m->total);
    int begin = !memcmp(m->op, "FILE", 4);
    int finish = !memcmp(m->op, "HASH", 4);
    if (!begin && !finish && memcmp(m->op, "DATA", 4)) return 0;
    if (!m->seq || geteuid() == 0) return 0;
    if (m->seq == drop.saved) {
        memcpy(m->op, "SAVE", 4);
        return 16;
    }
    if (begin && (drop.fd < 0 || m->seq != drop.seq)) {
        cancelDrop();
        if (off || size <= 16 || memchr(m->body, 0, size-16)) goto fail;
        drop.name = [[NSString alloc] initWithBytes:m->body length:size-16 encoding:NSUTF8StringEncoding];
        if (![drop.name length] || ![drop.name isEqualToString:[drop.name lastPathComponent]]
            || [drop.name isEqualToString:@"."] || [drop.name isEqualToString:@".."]
            || [drop.name rangeOfString:@":"].location != NSNotFound) goto fail;
        NSString *path = [NSHomeDirectory() stringByAppendingPathComponent:@"Desktop/.pt-drop-XXXXXX"];
        if (![path getFileSystemRepresentation:drop.path maxLength:sizeof drop.path]) goto fail;
        drop.fd = mkstemp(drop.path);
        if (drop.fd < 0) goto fail;
        drop.seq = m->seq;
        drop.total = total;
        drop.used = 0;
        CC_SHA256_Init(&drop.digest);
    }
    if (drop.fd < 0 || m->seq != drop.seq || total != drop.total) return 0;
    drop.last = time(NULL);
    if (finish && off == total && off == drop.used) {
        unsigned char digest[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256_Final(digest, &drop.digest);
        if (size != 16 + sizeof digest || memcmp(digest, m->body, sizeof digest)
            || fsync(drop.fd) || !publishDrop()) goto fail;
        drop.saved = m->seq;
        cancelDrop();
        memcpy(m->op, "SAVE", 4);
        return 16;
    }
    if (!begin && !finish && off == drop.used && off < total) {
        size_t n = MIN(Chunk, total-off);
        if (size != 16+n || write(drop.fd, m->body, n) != (ssize_t)n) goto fail;
        CC_SHA256_Update(&drop.digest, m->body, (CC_LONG)n);
        drop.used += n;
        if (drop.used != total && (drop.used / Chunk) % 8) return 0;
    }
    m->offset = htonl(drop.used);
    memcpy(m->op, "NEXT", 4);
    return 16;
fail:
    cancelDrop();
    memcpy(m->op, "FERR", 4);
    return 16;
}
