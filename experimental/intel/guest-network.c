// SPDX-License-Identifier: GPL-2.0-or-later
// Report the guest's active IPv4 address through diagnostic CPUID markers.
// The optional HTTP build only targets the isolated diagnostic endpoint.
#include <sys/types.h>
#include <sys/socket.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <unistd.h>
static void mark(unsigned phase)
{
    unsigned a=0x50544750;
    __asm__ volatile("cpuid" : "+a"(a), "+c"(phase) : : "rbx","rdx","memory");
}
#ifdef CHECK_HTTP
#include <string.h>
static int http(void)
{
    int fd=socket(AF_INET,SOCK_STREAM,0);
    if (fd<0) return 0;
    struct sockaddr_in addr={.sin_len=sizeof addr,.sin_family=AF_INET,.sin_port=htons(80),
                             .sin_addr={htonl(0xc0000201)}};
    static const char ask[]="GET /snow HTTP/1.0\r\nHost: 192.0.2.1\r\n\r\n";
    static const char want[]="HTTP/1.0 200 OK\r\nContent-Length: 7\r\n\r\nPtolemy";
    char buf[sizeof want];
    unsigned got=0;
    if (!connect(fd,(struct sockaddr *)&addr,sizeof addr) && write(fd,ask,sizeof ask-1)==sizeof ask-1) {
        while (got<sizeof want-1) {
            ssize_t n=read(fd,buf+got,sizeof want-1-got);
            if (n<=0) break;
            got+=n;
        }
    }
    close(fd);
    return got==sizeof want-1 && !memcmp(buf,want,got);
}
#endif
int main(void)
{
    mark(1);
    for (int attempt=0;attempt<45;attempt++) {
        struct ifaddrs *all=NULL;
        if (!getifaddrs(&all)) {
            int ok=0;
            for (struct ifaddrs *i=all;i;i=i->ifa_next)
                if (i->ifa_addr && i->ifa_addr->sa_family==AF_INET &&
                    ntohl(((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr)==0x0a4d000f)
                    ok=1;
            freeifaddrs(all);
            if (ok) {
                mark(2);
#ifdef CHECK_HTTP
                // A single reply can ride an unrelated USB completion.
                // Exercise repeated short reads under one guest timeout.
                alarm(25);
                for (unsigned i=0;i<15;i++) {
                    if (!http()) { mark(3); return 1; }
                }
                mark(4);
#endif
                return 0;
            }
        }
        sleep(1);
    }
    mark(7);
    return 1;
}
