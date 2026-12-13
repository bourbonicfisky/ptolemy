// Private fixed-size protocol between little-endian x86-64 and Apple silicon.
// Up to twelve opaque orthographic triangles per draw.
#pragma once
#include <stdint.h>
#include <sys/socket.h>
#include <errno.h>
#include <stddef.h>

// Distinct from every legal packed size. One acknowledgement per host image.
#define PT_ACK UINT32_C(0x80000000)
enum { WIDTH = 480, HEIGHT = 360, VERTICES = 36 };
typedef struct { float x, y, z, r, g, b; } Vertex;
typedef struct { Vertex v[VERTICES]; } Batch;
_Static_assert(sizeof(Batch) == 864, "Unexpected vertex layout");

static inline int transfer(int fd, void *buffer, size_t remaining, int writing) {
    char *p = buffer;
    while (remaining) {
        ssize_t n = writing ? send(fd, p, remaining, 0) : recv(fd, p, remaining, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        p += n;
        remaining -= n;
    }
    return 1;
}
