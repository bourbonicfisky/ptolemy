// Snow Leopard GUI session helper. Exchange text and receive user-initiated file drops.
#import <Cocoa/Cocoa.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <poll.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <sys/wait.h>

// The retail installer leaves Ethernet down. Only configure the dedicated
// virtual NIC, and only in an already privileged installer Terminal.
static int setup(void) {
    struct ifaddrs *list;
    char name[IFNAMSIZ] = {0};
    if (getifaddrs(&list)) return 0;
    for (struct ifaddrs *p = list; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_LINK) continue;
        struct sockaddr_dl *link = (struct sockaddr_dl *)p->ifa_addr;
        if (link->sdl_alen == 6 && !memcmp(LLADDR(link), "\x02\x50\x54\x43\x4c\x02", 6))
            strlcpy(name, p->ifa_name, sizeof name);
    }
    int configured = 0;
    for (struct ifaddrs *p = list; p; p = p->ifa_next)
        if (p->ifa_addr && p->ifa_addr->sa_family == AF_INET && !strcmp(name, p->ifa_name)
            && ((struct sockaddr_in *)p->ifa_addr)->sin_addr.s_addr == inet_addr("192.0.2.2"))
            configured = 1;
    freeifaddrs(list);
    if (configured) return 1;
    if (!name[0]) { puts("Missing PTCLIP interface"); return 0; }
    if (geteuid() != 0) {
        printf("Enable DHCP on %s or assign 192.0.2.2/30, then retry.\n", name);
        return 0;
    }
    pid_t child = fork();
    if (!child) {
        execl("/sbin/ifconfig", "ifconfig", name, "inet", "192.0.2.2", "netmask",
              "255.255.255.252", "up", (char *)NULL);
        _exit(1);
    }
    int status;
    return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

enum { Limit = 1024*1024, Chunk = 1200 };
struct Message { char op[4]; uint32_t seq, offset, total; unsigned char body[Chunk]; };

#include "pt-drop.h"

static size_t respond(struct Message *m, size_t size, NSPasteboard *pb) {
    static unsigned char text[Limit];
    static uint32_t seq, total, used;
    static int reading, valid;
    static NSInteger mark;
    static uint32_t marked;
    if (!memcmp(m->op, "MARK", 4)) {
        if (!marked || marked != m->seq) mark = [pb changeCount];
        marked = m->seq;
        memcpy(m->op, "ACK ", 4);
        return 16;
    }
    uint32_t off = ntohl(m->offset), len = ntohl(m->total);
    int get = !memcmp(m->op, "GET ", 4);
    if (!get && memcmp(m->op, "PUT ", 4)) return 0;
    if (!valid || seq != m->seq) {
        if (off) return 0;
        valid = 0;
        reading = get;
        used = 0;
        seq = m->seq;
        if (get) {
            if (marked != m->seq || [pb changeCount] == mark) goto fail;
            NSString *s = [pb stringForType:NSStringPboardType];
            NSData *d = [s dataUsingEncoding:NSUTF8StringEncoding];
            if (![d length] || [d length] > Limit) goto fail;
            total = (uint32_t)[d length];
            memcpy(text, [d bytes], total);
        } else {
            if (!len || len > Limit) goto fail;
            total = len;
        }
        valid = 1;
    }
    if (off >= total || reading != get) return 0;
    size_t n = MIN(Chunk, total-off);
    if (get) {
        memcpy(m->op, "TEXT", 4);
        m->total = htonl(total);
        memcpy(m->body, text+off, n);
        return 16+n;
    }
    if (len != total || size != 16+n || off > used) return 0;
    if (off == used) {
        memcpy(text+off, m->body, n);
        used += n;
        if (used == len) {
            NSString *s = [[[NSString alloc] initWithBytes:text length:len encoding:NSUTF8StringEncoding] autorelease];
            if (!s) goto fail;
            [pb declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
            if (![pb setString:s forType:NSStringPboardType]) goto fail;
        }
    }
    memcpy(m->op, "DONE", 4);
    return 16;
fail:
    valid = 0;
    memcpy(m->op, "FAIL", 4);
    return 16;
}

int main(void) {
    // Finder can start us before the private interface has its DHCP lease.
    for (unsigned attempt = 0; !setup(); ++attempt) {
        if (attempt >= 90 || geteuid() == 0) return 1;
        sleep(1);
    }
    NSAutoreleasePool *outer = [[NSAutoreleasePool alloc] init];
    struct sockaddr_in local = { .sin_family = AF_INET, .sin_addr.s_addr = inet_addr("192.0.2.2") };
    struct sockaddr_in host = { .sin_family = AF_INET, .sin_addr.s_addr = inet_addr("192.0.2.1"),
                                .sin_port = htons(48521) };
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (bind(fd, (void *)&local, sizeof local) || connect(fd, (void *)&host, sizeof host)) {
        perror("PTCLIP link unavailable"); return 1;
    }
    puts("Ptolemy clipboard active. Close this session to stop.");
    struct pollfd p = {fd, POLLIN, 0};
    for (;;) {
        if (drop.fd >= 0 && time(NULL) - drop.last > 60) cancelDrop();
        send(fd, "PTCL2", 5, 0);
        while (poll(&p, 1, 1000) > 0) {
            struct Message m;
            ssize_t size = recv(fd, &m, sizeof m, 0);
            if (size < 16) break;
            NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
            size_t n = receiveDrop(&m, size);
            if (!n) n = respond(&m, size, [NSPasteboard generalPasteboard]);
            if (n) send(fd, &m, n, 0);
            [pool drain];
        }
    }
    [outer drain];
}
