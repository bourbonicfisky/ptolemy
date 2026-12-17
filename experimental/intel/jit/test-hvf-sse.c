// SPDX-License-Identifier: GPL-2.0-or-later
#include "hvf-sse.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static size_t translate_test(const uint8_t *bytes, unsigned n)
{
    uint32_t out[MAX_WORDS];
    HVFFault sites[MAX_WORDS];
    return translate_hvf_scalar(bytes, n, 32, out, sites);
}

int main(void)
{
    uint8_t fp[] = {0xf2,0x0f,0x59,0x05,24,0,0,0};
    for (unsigned n = 0; n < sizeof(fp); ++n)
        assert(!translate_test(fp, n));
    assert(translate_test(fp, sizeof(fp)));
    fp[4]++;
    assert(!translate_test(fp, sizeof(fp))); // unaligned literal
    fp[4] = 64;
    assert(!translate_test(fp, sizeof(fp))); // beyond the literal pool
    fp[4] = 16;
    assert(!translate_test(fp, sizeof(fp))); // inside code
    uint8_t fold[] = {0x66,0x0f,0x28,0xd1, 0xf2,0x0f,0x59,0xd2,
                      0x83,0xfe,64,0x72,0xf3};
    assert(translate_test(fold, sizeof(fold)));
    for (unsigned i = 1; i < 8; ++i) {
        fold[12] = 0xf3 + i;
        assert(!translate_test(fold, sizeof(fold)));
    }
    uint8_t near[] = {0x81,0xfa,0,1,0,0, 0x0f,0x82,0xf4,0xff,0xff,0xff};
    for (unsigned n = 0; n < sizeof(near); ++n)
        assert(!translate_test(near, n));
    assert(translate_test(near, sizeof(near)));
    near[8]--;
    assert(!translate_test(near, sizeof(near)));
    uint8_t bad_store[] = {0x89,0x07};
    assert(!translate_test(bad_store, sizeof(bad_store)));
    uint8_t full[HVF_REGION_BYTES+1];
    for (unsigned i = 0; i < HVF_REGION_BYTES; i += 2)
        memcpy(full+i, (uint8_t[]){0x89,0x37}, 2);
    uint32_t out[MAX_WORDS];
    HVFFault sites[MAX_WORDS];
    assert(translate_hvf_scalar(full, HVF_REGION_BYTES, sizeof(full), out, sites));
    assert(!translate_hvf_scalar(full, sizeof(full), sizeof(full), out, sites));
    puts("PASS scalar decoder: bounds, literal pool, fused instructions, branch targets and stores");
}
