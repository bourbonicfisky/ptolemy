/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Lower RV530 straight-line pixel programs to the shared US banks. Each
 * node executes texture reads before arithmetic. Stage coordinates and
 * results separately so partial writes cannot overwrite a live channel. */
typedef struct {
    uint32_t alu[64][4], tex[16], node[4];
    unsigned na, nt, n, start;
} R500Banks;

static int r500_emit(R500Banks *b, uint32_t ra, uint32_t aa, uint32_t ri, uint32_t ai) {
    if (b->na == 64)
        return 0;
    uint32_t *a = b->alu[b->na++];
    a[0] = ra;
    a[1] = aa;
    a[2] = ri;
    a[3] = ai;
    return 1;
}

static int r500_move(R500Banks *b, unsigned src, unsigned dst, unsigned mask, unsigned select) {
    return r500_emit(b, src | (dst << 18) | ((mask & 7) << 23),
                     src | (dst << 18) | ((mask >> 3) << 23),
                     select | (21 << 7) | (20 << 14), 9 | (17 << 7) | (16 << 14));
}

/* Reserve T12:T13 for the inline LUT row centers, T14 for parallel
 * arithmetic, T16:T23 for coordinates and T24:T31 for samples. */
static int r500_addr(unsigned a, int alpha) {
    a &= 1023;
    if (alpha && (a == 0x88 || a == 0x94 || a == 0x9a || a == 0x9e))
        return a == 0x88 || a == 0x9a ? 12 : 13;
    int r = r500_source(a);
    return r >= 12 && r < 32 ? -1 : r;
}

static int r500_alu(R500Banks *b, const uint32_t *p) {
    unsigned rd = p[5] >> 4 & 255, ad = p[4] >> 4 & 255;
    unsigned mask = p[0] >> 11 & 15, out = p[0] >> 15 & 15;
    unsigned rop = p[5] & 15, aop = p[4] & 15;
    if ((p[0] & ~0x1ffb05u) || rd >= 12 || ad >= 12 || p[3] >> 26 >= 7 || p[4] >> 26 >= 7 ||
        (out && (p[0] & 3) != 1) || ((out & 7) && rd) || ((out & 8) && ad) ||
        (rop > 2 && rop != 5 && (rop < 8 || rop > 12)) ||
        (aop != 0 && aop != 1 && aop != 3 && aop != 6 && aop != 10) || (aop == 1 && rop != 2))
        return 0;
    uint32_t ra = 0, aa = 0;
    unsigned rgb[] = {p[3], p[3] >> 13, p[5] >> 12};
    unsigned alpha[] = {p[4] >> 12, p[4] >> 19, p[5] >> 25};
    for (unsigned j = 0; j < 3; j++) {
        int r = r500_addr(p[1] >> (10*j), 0), a = r500_addr(p[2] >> (10*j), 1);
        if (r < 0 || a < 0)
            return 0;
        ra |= (unsigned)r << (6*j);
        aa |= (unsigned)a << (6*j);
    }
    /* Dot products consume whole vectors. Scalarize other swizzles into
     * T14, then commit both halves together after all sources are read. */
    int dot = rop == 1 || rop == 2;
    /* DP4 with A.xy0w uses the original alpha bank. Stage only RGB in
     * T15, keeping the other selectors and the parallel alpha sources. */
    if (rop == 2 && (rgb[0] & 0x7ff) == 0x421 && !(rgb[1] & 3) && (p[4] & 0x03fff00f) == 0x00619001) {
        if (!r500_move(b, (ra >> 6) & 63, 15, 3, 0) || !r500_move(b, 0, 15, 4, 20))
            return 0;
        ra = (ra & ~(63u << 6)) | (15 << 6);
        rgb[0] = (rgb[0] & ~0x7ffu) | 0x221;
    }
    unsigned lanes = (mask | out) & 7;
    for (unsigned k = 0; k < 3; k++) {
        if (k && !(lanes & (1u << k)))
            continue;
        uint32_t ri = ((p[3] >> 26) << 27) | (rop << 23) | ((p[1] >> 30) << 21) | ((p[0] & 0x80000) << 11);
        /* Tag RV530 derivatives so reserved native R300 opcodes stay invalid. */
        if (rop == 11 || rop == 12)
            ri |= 1u << 31;
        uint32_t ai = ((p[4] >> 26) << 27) | (aop << 23) | ((p[2] >> 30) << 21) | ((p[0] & 0x100000) << 10);
        for (unsigned j = 0; j < 3; j++) {
            unsigned r = rgb[j] & 3, a = alpha[j] & 3;
            unsigned x = rgb[j] >> (2 + 3*k) & 7, y = alpha[j] >> 2 & 7;
            if (x == 7 || y == 7)
                return 0;
            static const unsigned lit[] = {0, 2, 1};
            unsigned rs = x >= 4 ? 20 + lit[x-4] : x == 3 ? (r == 3 ? 19 : 12+r)
                         : (r == 3 ? 15 : 4*r) + x + 1;
            unsigned as = y >= 4 ? 16 + lit[y-4] : y == 3 ? (a == 3 ? 15 : 9+a)
                         : (a == 3 ? 12 : 3*a) + y;
            if (dot && j < 2) {
                if ((rgb[j] >> 2 & 511) != 0x88)
                    return 0;
                rs = r == 3 ? 15 : 4*r;
            }
            ri |= (rs | ((rgb[j] >> 11 & 3) << 5)) << (7*j);
            ai |= (as | (alpha[j] & 96)) << (7*j);
        }
        unsigned m = dot ? lanes : lanes & (1u << k);
        if (!r500_emit(b, ra | (14 << 18) | (m << 23),
                       aa | (14 << 18) | ((!k && ((mask | out) & 8)) << 23), ri, ai))
            return 0;
        if (dot)
            break;
    }
    return r500_emit(b, 14 | (rd << 18) | ((mask & 7) << 23) | ((out & 7) << 26),
                     14 | (ad << 18) | ((mask >> 3) << 23) | ((out >> 3) << 24),
                     (21 << 7) | (20 << 14), 9 | (17 << 7) | (16 << 14));
}

static OpticsStateResult r500_multi(const OpticsR300State *s, unsigned first, unsigned end, OpticsR300Program *out) {
    R500Banks b = {0};
    unsigned rows = 0;
    for (unsigned i = first; i <= end; i++) {
        if (s->written[i] != 6)
            return OPTICS_STATE_UNKNOWN;
        if ((s->code[i][0] & 3) == 3) {
            /* The bank translation below only handles samplers 0 and 1.
             * Avoid building a partial program for wider RV530 groups. */
            if (s->code[i][1] & 0x000e0000u)
                return OPTICS_STATE_UNSUPPORTED;
            continue;
        }
        for (unsigned j = 0; j < 3; j++) {
            unsigned a = (s->code[i][2] >> (10*j)) & 1023;
            if (a == 0x88 || a == 0x94) rows |= 1;
            if (a == 0x9a || a == 0x9e) rows |= 2;
        }
    }
    if (rows == 3) /* Both pairs cannot share T12:T13. */
        return OPTICS_STATE_UNSUPPORTED;
    /* 1/32 = (half * half) / 8. Generate 1/64 and 3/64 without taking
     * a guest constant register. */
    if (rows && (!r500_emit(&b, 0, (13 << 18) | (1 << 23), 0, 18 | (18 << 7) | (16 << 14) | (6 << 27)) ||
        !r500_emit(&b, 0, 13 | (12 << 18) | (1 << 23), 0, 9 | (18 << 7) | (16 << 14)) ||
        !r500_emit(&b, 0, 13 | (12 << 6) | (13 << 18) | (1 << 23), 0, 9 | (17 << 7) | (10 << 14))))
        return OPTICS_STATE_UNSUPPORTED;
    /* Inline 0x9a and 0x9e select 5/64 and 7/64. Add 4/64 to both. */
    if (rows == 2) {
        if (!r500_emit(&b, 0, 12 | (13 << 6) | (15 << 18) | (1 << 23), 0, 9 | (17 << 7) | (10 << 14)))
            return OPTICS_STATE_UNSUPPORTED;
        for (unsigned t = 12; t <= 13; t++)
            if (!r500_emit(&b, 0, t | (15 << 6) | (t << 18) | (1 << 23), 0, 9 | (17 << 7) | (10 << 14)))
                return OPTICS_STATE_UNSUPPORTED;
    }
    for (unsigned i = first; i <= end;) {
        const uint32_t *p = s->code[i];
        if ((p[0] & 3) != 3) {
            if (!!(p[0] & 256) != (i == end) || !r500_alu(&b, p))
                return OPTICS_STATE_UNSUPPORTED;
            i++;
            continue;
        }
        unsigned begin = i, pending[12] = {0}, base = b.nt;
        while (i <= end && (s->code[i][0] & 3) == 3) {
            p = s->code[i];
            unsigned src = p[2] & 255, dst = p[2] >> 16 & 255;
            unsigned unit = p[1] >> 16 & 15, route = p[2] >> 8 & 255, tmp = 16 + i - begin;
            if (tmp >= 24 || b.nt >= 16 || src >= 12 || dst >= 12 ||
                (pending[src] & (route == 12 ? 9 : route == 36 ? 7 : 3)) ||
                (p[0] & ~0x7c04u) != 3 || (p[1] & ~0x0e010000u) != 0x400000 ||
                (p[2] >> 24 != 0xe4 && p[2] >> 24 != 0xc6) || p[3] || p[4] || p[5])
                return OPTICS_STATE_UNSUPPORTED;
            pending[dst] |= (p[0] >> 11) & 15;
            if (p[1] & (1u << 27)) {
                if (unit || route != 4 || !r500_emit(&b, src | (63 << 6) | (tmp << 18) | (3 << 23),
                                                     0, (4 << 7) | (20 << 14), 0))
                    return OPTICS_STATE_UNSUPPORTED;
            } else if ((route != 4 && route != 12 && route != 36) ||
                       !r500_move(&b, src, tmp, route == 36 ? 7 : 1, route == 36 ? 0 : 1) ||
                       !r500_move(&b, src, tmp, 2, route == 12 ? 12 : 2))
                return OPTICS_STATE_UNSUPPORTED;
            b.tex[b.nt++] = (1 << 15) | (unit << 11) | ((tmp + 8) << 6) | tmp;
            i++;
        }
        if (b.n == 3 || i > end)
            return OPTICS_STATE_UNSUPPORTED;
        b.node[b.n] |= b.start | ((b.na - b.start - 1) << 6);
        b.start = b.na;
        b.node[++b.n] = (base << 12) | ((b.nt - base - 1) << 17);
        for (unsigned j = begin; j < i; j++) {
            p = s->code[j];
            unsigned dst = p[2] >> 16 & 255, mask = p[0] >> 11 & 15;
            /* Identity RGBA needs just one masked move, even for seven taps. */
            if ((p[2] >> 24) == 0xe4) {
                if (!r500_move(&b, 24 + j - begin, dst, mask, 0))
                    return OPTICS_STATE_UNSUPPORTED;
                continue;
            }
            for (unsigned k = 0; k < 4; k++)
                if ((mask & (1 << k)) && !r500_move(&b, 24 + j - begin, dst, 1 << k,
                                                    1 + ((p[2] >> (24 + k*2)) & 3)))
                    return OPTICS_STATE_UNSUPPORTED;
        }
    }
    if (!b.nt || !(s->code[end][0] & 0x78000))
        return OPTICS_STATE_UNSUPPORTED;
    b.node[b.n] |= b.start | ((b.na - b.start - 1) << 6) | (1 << 22);
    uint32_t *w = out->words;
    w[0] = b.n;
    w[1] = 31;
    w[2] = ((b.na - 1) << 6) | ((b.nt - 1) << 18);
    memcpy(w + 6 - b.n, b.node, (b.n + 1) * sizeof *w);
    memcpy(w + 7, b.tex, b.nt * sizeof *w);
    for (unsigned j = 0; j < 4; j++)
        for (unsigned i = 0; i < b.na; i++)
            w[7 + b.nt + j*b.na + i] = b.alu[i][j];
    out->count = 7 + b.nt + 4*b.na;
    return OPTICS_STATE_OK;
}
