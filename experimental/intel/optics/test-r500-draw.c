/* SPDX-License-Identifier: GPL-2.0-or-later */
/* RV530 fragment programs with depth output, an output target and IF/ELSE/ENDIF through the draw builder: which
 * draws it builds and which it refuses, with the reason. No GPU. */
#include "../../../src/optics/draw.c"
#include <assert.h>
#include <stdio.h>
#include "../../../tests/r300-test.h"

enum { K = 0x100, WRITE = 0x7800, OUT = 0x78001, LAST = 0x100 };
/* dst = src (MAD src * 1 + 0); rgb and alpha are or-ed into US_ALU_RGB_INST and US_ALU_ALPHA_INST. */
static void put_move(uint32_t *w, uint32_t control, unsigned src, unsigned dst, uint32_t rgb, uint32_t alpha) {
    const uint32_t v[6] = {control, src | K << 10 | K << 20, src | K << 10 | K << 20,
                           0x00db0220 | rgb, 0x00c0c000 | dst << 4 | alpha, 0x20490000 | dst << 4};
    memcpy(w, v, sizeof v);
}
static void put_flow(uint32_t *w, uint32_t inst, unsigned address) {
    const uint32_t v[6] = {0x402, 0, inst, address << 16, 0, 0};
    memcpy(w, v, sizeof v);
}
static void upload(OpticsR300State *s, const uint32_t *code, unsigned count, unsigned first) {
    assert(optics_r500_write(s, 0x4630, (first + count - 1) << 16 | first) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, first) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 6 * count; i++)
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
}
/* Builds the triangle with the program in the registers; NULL when built (the draw in *d), else the reason. */
static const char *build(OpticsR300State *s, OpticsDraw *d) {
    const char *why = NULL;
    if (optics_draw_build_family(d, regs, s, 0x35, TRIANGLE, 13, NULL, NULL, NULL, 1, &why))
        return NULL;
    assert(why);
    return why;
}
int main(void) {
    OpticsR300State *s = optics_r300_state_create(1);
    assert(s);
    triangle_state(s);
    wr(s, 0x43e0, 0); /* the RV530's scissor has no offset */
    wr(s, 0x43e4, 63 | 63u << 13);
    wr(s, 0x4e0c, 15);
    wr(s, 0x4e38, 6u << 21 | 64);
    uint32_t code[6 * 8];
    OpticsDraw d;
    const char *why;
    /* The colour and, with W_OMASK, its alpha as depth. */
    put_move(code, WRITE, K | 1, 2, 0, 0);
    put_move(code + 6, OUT | LAST, 2, 0, 0, 1u << 31);
    upload(s, code, 2, 0);
    wr(s, 0x4bd8, 1);
    wr(s, 0x46b4, 1);
    why = build(s, &d);
    if (why)
        fprintf(stderr, "%s\n", why);
    assert(!why && d.us->words[0] == PT_R2_R500_US && d.us->writes_depth && d.us->outputs == 1);
    optics_draw_free(&d);
    /* The same program while the registers take the rasterizer's depth, a zero W, or W from the rasterizer. */
    const uint32_t off[][2] = {{0, 1}, {1, 0}, {1, 5}, {1, 2}};
    for (unsigned k = 0; k < 4; k++) {
        wr(s, 0x4bd8, off[k][0]);
        wr(s, 0x46b4, off[k][1]);
        why = build(s, &d);
        assert(why && strstr(why, "writes depth without FG_DEPTH_SRC"));
    }
    /* Without W_OMASK neither register matters. */
    put_move(code + 6, OUT | LAST, 2, 0, 0, 0);
    upload(s, code, 2, 0);
    assert(!build(s, &d) && !d.us->writes_depth);
    optics_draw_free(&d);
    /* An output to the second target: decoded, and refused here (one colour target is modelled). */
    put_move(code + 6, OUT, 2, 0, 1u << 29, 1u << 29);
    put_move(code + 12, OUT | LAST, 2, 0, 0, 0);
    upload(s, code, 3, 0);
    why = build(s, &d);
    assert(why && strstr(why, "colour target other than the first"));
    /* if (T2.x != 0) T3 = C1; else T3 = C2; out T3 - at code address 100. */
    put_move(code, WRITE | 3 << 23, K | 1, 2, 1u << 31, 0);
    put_flow(code + 6, 0x0f << 8 | 2 << 24 | 2 << 26, 104);
    put_move(code + 12, WRITE, K | 1, 3, 0, 0);
    put_flow(code + 18, 1 << 4 | 1 << 16 | 1 << 26, 106);
    put_move(code + 24, WRITE, K | 2, 3, 0, 0);
    put_flow(code + 30, 1 << 5 | 1 << 16 | 1 << 24, 106);
    put_move(code + 36, OUT | LAST, 3, 0, 0, 0);
    upload(s, code, 7, 100);
    why = build(s, &d);
    if (why)
        fprintf(stderr, "%s\n", why);
    assert(!why && d.us->step_count == 7 && d.us->step[1].kind == PT_R2_STEP_FLOW);
    uint64_t id = d.us_id;
    optics_draw_free(&d);
    /* The same program at another code address is the same program. */
    put_flow(code + 6, 0x0f << 8 | 2 << 24 | 2 << 26, 304);
    put_flow(code + 18, 1 << 4 | 1 << 16 | 1 << 26, 306);
    put_flow(code + 30, 1 << 5 | 1 << 16 | 1 << 24, 306);
    upload(s, code, 7, 300);
    assert(!build(s, &d) && d.us_id == id);
    optics_draw_free(&d);
    /* A loop in its place is refused by the decoder; the draw says so. */
    put_flow(code + 6, 1 | 0x0f << 8 | 2 << 24 | 2 << 26, 304);
    upload(s, code, 7, 300);
    why = build(s, &d);
    assert(why);
    printf("PASS: RV530 draws with depth output and IF/ELSE/ENDIF built (program %llu); depth without its registers, "
           "a second colour target and a loop refused (\"%s\")\n", (unsigned long long)id, why);
    optics_r300_state_destroy(s);
    return 0;
}
