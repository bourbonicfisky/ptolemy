// SPDX-License-Identifier: GPL-2.0-or-later
// Controlled boot-sector harness only. Never attach this to an installer.
#include "frontend.h"
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef PT_OPTICS_METAL
extern void *MTLCreateSystemDefaultDevice(void);
#else
int optics_draw_reference(void *, PtRadeon *, const OpticsDraw *, const char **);
#endif

enum { RAM = 64 << 20, WIDTH = 640, HEIGHT = 480 };
static int verify(PtRadeon *card) {
    static uint32_t pixels[HEIGHT][WIDTH];
    uint32_t w, h, bpp, line;
    OpticsFrontendStats stats;
    optics_frontend_stats(card, &stats);
    if (stats.failed || stats.draws != 2 || stats.draws_refused || stats.blits != 1 || stats.blits_refused ||
        stats.packets_refused || stats.writebacks != 1 ||
        stats.translate_faults || stats.unknown_writes || !optics_frontend_idle(card) ||
        optics_frontend_cpu_view_xor(card) ||
        optics_frontend_scanout(card, (uint8_t *)pixels, sizeof pixels, &w, &h, &bpp, &line) != sizeof pixels ||
        w != WIDTH || h != HEIGHT || bpp != 32 || line != WIDTH * 4)
        return 1;
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x) {
            // Test pixel centers with integer edge equations. Neither
            // diagonal intersects a center, so no edge tie is ambiguous.
            uint32_t expected = 0;
            if (x >= 2 && x < 7 && y >= 3 && y < 7) expected = 0xff1a334du;
            if (x >= 16 && y >= 16 && (2*x-31)*31 + (2*y-31)*32 < 2*32*31) expected = 0xffff0000u;
            if (x >= 20 && y >= 20 && (2*x-39)*15 + (2*y-39)*16 < 2*16*15) expected = 0xffbf0040u;
            if (pixels[y][x] != expected) {
                fprintf(stderr, "Optics pixel (%u,%u): %08x expected %08x\n", x, y, pixels[y][x], expected);
                return 1;
            }
        }
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--check-metal")) {
#ifdef PT_OPTICS_METAL
        return MTLCreateSystemDefaultDevice() ? 0 : 77;
#else
        return 1;
#endif
    }
    int fd = open("guest.ram", O_RDWR | O_NOFOLLOW);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size != RAM) return 1;
    uint8_t *ram = mmap(NULL, RAM, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (ram == MAP_FAILED) return 1;
    PtRadeonConfig config = {.ram = {ram, RAM, NULL}, .width = WIDTH, .height = HEIGHT, .vram_mb = 64};
#ifdef PT_OPTICS_METAL
    optics_frontend_set_executor(optics_metal_executor());
#else
    static const OpticsExecutor executor = {.draw = optics_draw_reference};
    optics_frontend_set_executor(&executor);
#endif
    PtRadeon *card;
    if (pt_radeon_create(&card, &config)) return 1;
    uint8_t pci[256] = {0x02, 0x10, 0x44, 0x4e};
    pt_radeon_config(card, pci, NULL);
    // One outstanding access. The guest publishes its request with xchg,
    // then waits for the release store before reading the data or fence.
    _Atomic uint32_t *ready = (_Atomic uint32_t *)(ram + 0x5000);
    int result = 1;
    alarm(20);
    for (unsigned i = 0; i < 64; ++i) {
        while (atomic_load_explicit(ready, memory_order_acquire) != 0x50544f50) usleep(100);
        uint32_t offset;
        memcpy(&offset, ram + 0x5004, 4);
        uint8_t *value = ram + 0x5008;
        unsigned op = ram[0x500c];
        if (op == 4) {
            result = verify(card);
        } else if (op == 1 || op == 2 || op == 3) {
            int err = op == 3 ? pt_radeon_vram(card, offset, value, 4, 0)
                              : pt_radeon_mmio(card, offset, value, 4, op == 1);
            if (err) break;
        } else break;
        // Metal can retire the scratch write asynchronously. Drain the
        // submission before handing the mailbox back to the test CPU.
        if (op == 1 && offset == 0x714) {
            for (uint64_t tick = 1; !optics_frontend_idle(card) && tick <= 5000; ++tick) {
                pt_radeon_service(card, tick * 1000000);
                usleep(1000);
            }
            if (!optics_frontend_idle(card)) break;
        }
        atomic_store_explicit(ready, 0, memory_order_release);
        if (op == 4) break;
    }
    pt_radeon_close(card);
    munmap(ram, RAM);
    return result;
}
