#include "gl-runs.h"
#include <assert.h>
#include <stdio.h>

static uint8_t src[FRAME_BYTES], dst[FRAME_BYTES], data[FRAME_BYTES];

static uint32_t check(int mixed) {
    uint32_t size = packFrame(data, src, mixed);
    assert(0 < size && size <= FRAME_BYTES);
    memset(dst, 0x55, sizeof(dst));
    assert(unpackFrame(dst, data, size));
    assert(!memcmp(src, dst, sizeof(src)));
    return size;
}

int main(void) {
    assert(check(1) == 8);
    for (unsigned i=0; i<FRAME_BYTES; ++i) src[i] = i / 1024;
    uint32_t uniform = check(0);
    assert(check(1) == uniform);
    for (unsigned i=0; i<FRAME_BYTES; ++i) src[i] = i;
    assert(check(1) == FRAME_BYTES);
    assert(check(0) == FRAME_BYTES);

    // Two gradient segments around a constant interior, including a
    // final short run that must be flushed at the end of the frame.
    memset(src + 40000, 0, FRAME_BYTES-80000);
    assert(check(0) == 160008);
    assert(check(1) == 80016);
    for (unsigned i=0; i<FRAME_BYTES; ++i) src[i] = (i/8) % 16;
    memset(src + 8000, 0xff, FRAME_BYTES-8000);
    assert(check(1) == 8012);

    // Both word and double-word packet boundaries are valid.
    memset(src, 0, FRAME_BYTES);
    src[16] = 1;
    src[20] = 2;
    src[24] = 3;
    assert(check(1) == 8 + 16 + 8);
    src[24] = 0;
    assert(check(1) == 8 + 12 + 8);

    // Exercise mixed runs of one to seven pixels at varying offsets.
    for (unsigned j=0; j<16; ++j) {
        for (unsigned i=0; i<FRAME_BYTES;) {
            unsigned n = 4 * (1 + (i/4 + j) % 7);
            if (n > FRAME_BYTES-i) n = FRAME_BYTES-i;
            memset(src+i, (i/4) & 255, n);
            i += n;
        }
        check(1);
        check(0);
    }
    assert(!unpackFrame(dst, data, FRAME_BYTES+1));
    assert(!unpackFrame(dst, data, 7));
    assert(!unpackFrame(dst, data, 0));
    uint32_t tags[] = {0, 1, UINT32_MAX, PT_LITERAL, PT_LITERAL | 2, PT_LITERAL | 0x40000000};
    for (unsigned i=0; i<sizeof(tags)/sizeof(tags[0]); ++i) {
        memcpy(data, &tags[i], 4);
        assert(!unpackFrame(dst, data, 4));
        assert(!unpackFrame(dst, data, 8));
    }
    uint32_t overflow[] = {FRAME_BYTES/4, 0, PT_LITERAL | 1, 0};
    assert(!unpackFrame(dst, (uint8_t *)overflow, sizeof(overflow)));
    puts("PASS: RGBA runs, literals, raw fallback and invalid lengths");
}
