/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the same decoded packet through the CP and the individual
 * register handlers. Access the private mirrors only in this test. */
#include "frontend.c"
#include "r300_state.c"
#include <assert.h>

static PtRadeon scalar, packet;

static void init_device(PtRadeon *d) {
    uint32_t id = 0x71c51002;
    memcpy(d->pci, &id, sizeof id);
    d->r300 = optics_r300_state_create(1);
    assert(d->r300);
}

static void reference(const PtR2Pm4Packet *p) {
    for (uint32_t i = 0; i < p->words; ++i) {
        uint32_t a, v;
        assert(pt_r2_pm4_write(p, i, &a, &v));
        reg_write(&scalar, a, v, 1);
    }
    scalar.stats.packets++;
    scalar.stats.type0_words += p->words;
}

static void check(uint32_t base, unsigned count, unsigned repeat, uint32_t first) {
    uint32_t data[1025];
    assert(count > 0 && count <= 1024);
    data[0] = ((count - 1) << 16) | (repeat << 15) | (base >> 2);
    for (unsigned i = 0; i < count; ++i)
        data[i + 1] = first + i * 101;
    PtR2Pm4Packet p;
    assert(pt_r2_pm4_decode(data, (count + 1) * 4, &p, NULL) == PT_R2_PM4_PACKET);
    uint64_t sp = scalar.r300->pvs_generation, su = scalar.r300->us_generation;
    uint64_t pp = packet.r300->pvs_generation, pu = packet.r300->us_generation;
    reference(&p);
    assert(!execute(&packet, &p));
    assert(!memcmp(scalar.reg, packet.reg, sizeof packet.reg));
    assert(!memcmp(&scalar.stats, &packet.stats, sizeof packet.stats));
    assert((scalar.r300->pvs_generation != sp) == (packet.r300->pvs_generation != pp));
    assert((scalar.r300->us_generation != su) == (packet.r300->us_generation != pu));
    /* The generation sequence is global, so different devices have
     * distinct IDs even after identical uploads. Compare the storage. */
    assert(!memcmp(scalar.r300, packet.r300, offsetof(OpticsR300State, us_generation)));
}

int main(void) {
    init_device(&scalar);
    init_device(&packet);
    for (unsigned a = 0x2200; a <= 0x4dfc; a += 4) {
        if (a > 0x22dc && a < 0x4000)
            continue;
        unsigned left = ((a < 0x4000 ? 0x22e0 : 0x4e00) - a) / 4;
        check(a, left < 27 ? left : 27, 0, 5);
        check(a, 32, 1, 17);
    }
    check(0x2200, 1, 0, 0);
    check(0x2208, 96, 1, 1);
    check(0x2204, 128, 1, 2);
    check(0x4250, 1, 0, 0x10000);
    check(0x4254, 1024, 1, 3);
    check(0x4250, 1, 0, 511);
    check(0x4254, 5, 1, 4);
    check(0x4254, 8, 1, 5);
    check(0x4dfc, 12, 0, 42); /* crosses into the target-change path */
    optics_r300_state_destroy(scalar.r300);
    optics_r300_state_destroy(packet.r300);
    puts("PASS: RV530 packet and scalar state, counters and generation changes");
}
