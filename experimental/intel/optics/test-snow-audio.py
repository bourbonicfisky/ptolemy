"""Exercise the patched USB ring with the same variable packets as AppleUSBAudio."""
import subprocess
import sys
import tempfile
from pathlib import Path

source = (Path(sys.argv[1]) / 'hw/usb/dev-audio.c').read_text()
ohci = (Path(sys.argv[1]) / 'hw/usb/hcd-ohci.c').read_text()
# Compile the actual producer and consumer with a bounded USB packet fixture.
fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define g_malloc malloc
#define g_free free
typedef struct {
    struct { size_t size; } iov;
    size_t copied;
    uint8_t bytes[768];
} USBPacket;
static void usb_packet_copy(USBPacket *p, void *dst, size_t n)
{
    assert(n <= p->iov.size - p->copied);
    memcpy(dst, p->bytes + p->copied, n);
    p->copied += n;
}
"""
fixture += source[source.index('#define USBAUDIO_PACKET_SIZE_BASE'):source.index('#define USBAUDIO_PACKET_INTERVAL')]
fixture += source[source.index('struct streambuf {'):source.index('struct USBAudioState {')]
fixture += r"""
/* Exercise the controller's actual split-page DMA copy and length calculation. */
typedef uint32_t dma_addr_t;
typedef int DMADirection;
typedef struct {
    uint32_t localmem_base, hcca, frame_number;
    uint8_t *as;
} OHCIState;
#define MEMTXATTRS_UNSPECIFIED 0
#define OHCI_PAGE_MASK 0xfffff000u
#define OHCI_OFFSET_MASK 0xfffu
#define trace_usb_ohci_iso_td_bad_cc_overrun(a,b) ((void)0)
static int dma_memory_rw(uint8_t *ram, uint32_t addr, void *buf, size_t n,
                         int dir, int attrs)
{
    assert(addr < 16384 && n <= 16384 - addr);
    memcpy(buf, ram + addr, n);
    return 0;
}
"""
fixture += ohci[ohci.index('static int ohci_copy_iso_td('):ohci.index('#define USUB(')]
fixture += r"""
static unsigned published, failed, interrupts;
#define OHCI_INTR_FNO 32
static int ohci_put_hcca(OHCIState *ohci, uint32_t addr, unsigned *value)
{
    if (failed) return 1;
    published = *value;
    return 0;
}
static void ohci_set_interrupt(OHCIState *ohci, unsigned mask)
{
    assert(published == ohci->frame_number && mask == OHCI_INTR_FNO);
    interrupts++;
}
static void ohci_die(OHCIState *ohci) { assert(failed); }
static void complete_frame(OHCIState *ohci)
{
    unsigned hcca = ohci->frame_number;
"""
start = ohci.index('    /* Writeback HCCA */', ohci.index('static void ohci_frame_boundary('))
fixture += ohci[start:ohci.index('\n}', start) + 2]
fixture += r"""
static int packet(OHCIState *ohci, uint32_t start_addr, uint32_t end_addr,
                  uint8_t *data, size_t expected)
{
    size_t len;
"""
marker = '        end_addr = next_offset;\n    }\n'
start = ohci.index(marker, ohci.index('static int ohci_service_iso_td(')) + len(marker)
fixture += ohci[start:ohci.index('    if (len > sizeof(buf))', start)]
fixture += r"""
    assert(len == expected);
    return ohci_copy_iso_td(ohci, start_addr, end_addr, data, len, 0);
}

int main(void)
{
    uint8_t ram[16384] = {0}, data[180];
    OHCIState controller = { .as = ram };
    for (unsigned i = 1; i <= 131072; ++i) {
        controller.frame_number = i & 0xffff;
        complete_frame(&controller);
        assert(interrupts == i / 32768);
    }
    failed = 1;
    complete_frame(&controller);
    assert(interrupts == 4);
    for (unsigned n = 176; n <= 180; n += 4) {
        for (unsigned page = 1; page <= 3; page += 2) {
            unsigned a = page * 4096, b = (4 - page) * 4096;
            for (unsigned j = 0; j < n; ++j) {
                ram[j < 64 ? a + 4032 + j : b + j - 64] = (uint8_t)j;
            }
            memset(data, 0, n);
            assert(!packet(&controller, a + 4032, b + n - 65, data, n));
            for (unsigned j = 0; j < n; ++j) assert(data[j] == j);
        }
        assert(!packet(&controller, 4096, 4096+n-1, data, n));
    }
    assert(packet(&controller, 4100, 4096, data, 0));
    struct streambuf b = {0};
    USBPacket p = {0};
    streambuf_init(&b, 384, 2);
    for (unsigned i = 0; i < 1000; ++i) {
        p.iov.size = i % 10 == 9 ? 180 : 176;
        p.copied = 0;
        for (size_t j = 0; j < p.iov.size; ++j) p.bytes[j] = (uint8_t)(i + j);
        streambuf_put(&b, &p, 2, false);
        assert(p.copied == p.iov.size);
        for (size_t offset = 0; offset < p.iov.size;) {
            size_t n;
            uint8_t *data = streambuf_get(&b, &n);
            assert(data && n && n <= p.iov.size - offset);
            assert(!memcmp(data, p.bytes + offset, n));
            b.cons += n;
            offset += n;
        }
    }
    assert(b.prod == 44100 * 4 && b.prod == b.cons);
    /* Drain in bursts like a host callback. Cross both the ring boundary
     * and the 32-bit byte counter boundary with separate stereo channels. */
    streambuf_init(&b, 4096, 2);
    uint64_t start = UINT32_MAX - 1023;
    b.prod = b.cons = start;
    for (unsigned i = 0; i < 2000; ++i) {
        p.iov.size = i % 10 == 9 ? 180 : 176;
        p.copied = 0;
        for (size_t j = 0; j < p.iov.size; j += 4) {
            uint16_t left = (b.prod - start + j) / 4, right = ~left;
            memcpy(p.bytes + j, &left, 2);
            memcpy(p.bytes + j + 2, &right, 2);
        }
        streambuf_put(&b, &p, 2, false);
        assert(p.copied == p.iov.size);
        if (i % 10 != 9) continue;
        while (b.cons < b.prod) {
            size_t n;
            uint8_t *data = streambuf_get(&b, &n);
            assert(data && n && !(n % 4));
            n = MIN(n, 128 * 4);
            for (size_t j = 0; j < n; j += 4) {
                uint16_t left = (b.cons - start + j) / 4, right = ~left;
                assert(!memcmp(data + j, &left, 2));
                assert(!memcmp(data + j + 2, &right, 2));
            }
            b.cons += n;
        }
    }
    assert(b.prod == start + 88200 * 4 && b.cons == b.prod);
    streambuf_init(&b, 384, 2);
    p.copied = 0;
    p.iov.size = 192;
    streambuf_put(&b, &p, 2, false);
    assert(!p.copied);
    streambuf_put(&b, &p, 2, true);
    assert(p.copied == 192);
    p.iov.size = 180;
    p.copied = 0;
    streambuf_put(&b, &p, 2, false);
    assert(p.copied == 180);
    p.copied = 0;
    streambuf_put(&b, &p, 2, false);
    assert(!p.copied);
    streambuf_fini(&b);
}
"""
with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / 'test-usb-audio'
    subprocess.run(['cc', '-Wall', '-Werror', '-x', 'c', '-', '-o', exe],
                   input=fixture, text=True, check=True)
    subprocess.run([exe], check=True)
print('PASS: USB page order, 44.1 kHz stereo, burst reads across 4 GiB, full ring and 48 kHz multichannel mode')
