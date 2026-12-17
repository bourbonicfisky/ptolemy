// SPDX-License-Identifier: GPL-2.0-or-later
#define PT_HOST_TEST
#define PT_RV_BOOT
#include <assert.h>
#include <string.h>
#include "efi-x1600.h"

static I word(const B *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | (I)p[3] << 24;
}

// Decode the RV530 feedback and reference fields as the guest does.
static I clockKHz(I pll) {
    I feedback = ((pll >> 5) & 255) | 1;
    I reference = ((pll >> 2) & 7) + 1;
    I post = 2 + ((pll >> 16) & 15) + ((pll >> 20) & 15);
    return 27000 * (feedback + 1) / reference / post;
}

int main(void) {
    I regs[4] = {0, 0, 0x34, 0};
    rvClocks(regs);
    assert(regs[2] == 0x34 && regs[3] == rvMemoryPLL);
    assert(clockKHz(rvSystemPLL) == 486000);
    assert(clockKHz(rvMemoryPLL) == 405000);
    B data[sizeof properties + 1];
    U size = 0;
    assert(getProperties(NULL, NULL, &size) == ((1ULL << 63) | 5));
    assert(size < sizeof data && size > 42);
    memset(data, 0xab, sizeof data);
    size--;
    assert(getProperties(NULL, data, &size) == ((1ULL << 63) | 5));
    assert(data[0] == 0xab && getProperties(NULL, data, &size) == 0);
    assert(data[size] == 0xab && word(data) == size && word(data+4) == 1);
    assert(word(data+8) == 1 && word(data+12) == size-12);
    assert(data[37] == 3 && word(data+38) == 0x4ff7f);
    unsigned sum = 0;
    for (I i = 0; i < sizeof panel; i++)
        sum += panel[i];
    assert(!(sum & 255) && panel[126] == 0);
    const B *timing = panel + 54;
    const PtPanelMode *m = pt_panel(PT_WIDTH);
    assert(m && m->height == PT_HEIGHT);
    assert(timing[8] == m->hfront && timing[9] == m->hsync && timing[17] == m->flags);
    assert((timing[0] | timing[1] << 8) == (int)m->khz / 10);
    assert((timing[2] | (timing[4] & 0xf0) << 4) == PT_WIDTH);
    assert((timing[3] | (timing[4] & 0x0f) << 8) == (int)m->htotal - PT_WIDTH);
    assert((timing[5] | (timing[7] & 0xf0) << 4) == PT_HEIGHT);
    assert((timing[6] | (timing[7] & 0x0f) << 8) == (int)m->vtotal - PT_HEIGHT);
    I pos = 42, found = 0, panels = 0;
    for (I i = 0; i < word(data+16); i++) {
        assert(pos + 4 <= size);
        I key = word(data+pos);
        assert(key >= 6 && !(key & 1) && key + 4 <= size-pos);
        assert(!data[pos+key-2] && !data[pos+key-1]);
        const B *name = data+pos+4;
        pos += key;
        I value = word(data+pos);
        assert(value >= 4 && value <= size-pos);
        if (key == 20 && !memcmp(name, "@\0" "0\0,\0n\0a\0m\0e\0\0", 16)) {
            assert(value == 14 && !memcmp(data+pos+4, "ATY,Wormy", 10));
            found++;
        }
        if (value == sizeof panel + 4 && !memcmp(data+pos+4, panel, sizeof panel))
            panels++;
        pos += value;
    }
    assert(pos == size && found == 1 && panels == 2);
}
