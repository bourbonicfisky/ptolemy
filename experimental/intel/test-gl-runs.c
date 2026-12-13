#include "gl-runs.h"
#include <assert.h>
#include <stdio.h>

static uint8_t src[FRAME_BYTES], dst[FRAME_BYTES], data[FRAME_BYTES];

static void check(int compressed) {
    uint32_t size = packFrame(data, src);
    assert((size < FRAME_BYTES) == compressed);
    assert(unpackFrame(dst, data, size));
    assert(!memcmp(src, dst, sizeof(src)));
}

int main(void) {
    check(1);
    for (unsigned i=0; i<FRAME_BYTES; ++i) src[i] = i / 1024;
    check(1);
    for (unsigned i=0; i<FRAME_BYTES; ++i) src[i] = i;
    check(0);
    assert(!unpackFrame(dst, data, FRAME_BYTES+1));
    assert(!unpackFrame(dst, data, 7));
    memset(data, 0, sizeof(data));
    assert(!unpackFrame(dst, data, 8));
    data[0] = 1;
    assert(!unpackFrame(dst, data, 8));
    memset(data, 255, 8);
    assert(!unpackFrame(dst, data, 8));
    puts("PASS: RGBA runs, raw fallback and invalid lengths");
}
