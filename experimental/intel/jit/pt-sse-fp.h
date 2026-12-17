/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Included at the end of QEMU's x86 fpu_helper.c on AArch64.
 * Match softfloat's hardfloat contract: nearest-even and sticky inexact.
 * The host FP environment is the same as for QEMU's float{32,64}_gen2.
 * Bound the input exponents so no result check is needed.
 * Re-run the entire original instruction before writing any destination
 * lane if a source needs special handling. */
#ifndef PT_SSE_FP_H
#define PT_SSE_FP_H

static inline bool pt_fp_ready(const float_status *s)
{
    return (get_float_exception_flags(s) & float_flag_inexact) &&
           get_float_rounding_mode(s) == float_round_nearest_even;
}

/* For binary32, exponents -61..61 imply products in [2^-122,2^124)
 * in magnitude. Nonzero sums/differences are at least 2^-84. For
 * binary64, -510..510 imply [2^-1020,2^1022) and at least 2^-562.
 * Signed zero is also safe with a bounded partner or another zero.
 * Exact cancellation is safe. Neither overflow nor underflow can occur. */
static inline bool pt_fp32_bounded(uint32_t bits)
{
    return ((bits << 1) == 0) | (((bits >> 23) & 255u) - 66u < 123u);
}

/* Check all eight inputs together so the compiler can vectorize the guard. */
static inline bool pt_packed32(const uint32_t x[4], const uint32_t y[4])
{
    bool safe = true;
    for (int i = 0; i < 4; i++) {
        safe &= pt_fp32_bounded(x[i]);
        safe &= pt_fp32_bounded(y[i]);
    }
    return safe;
}

/* The shorter two-lane check measured faster with early exits. */
static inline bool pt_packed64(const uint64_t x[2], const uint64_t y[2])
{
    for (int i = 0; i < 2; i++) {
        if (((x[i] >> 52) & 2047u) - 513u >= 1021u ||
            ((y[i] >> 52) & 2047u) - 513u >= 1021u) {
            return false;
        }
    }
    return true;
}

static inline bool pt_scalar32(float x)
{
    return fabsf(x) >= 0x1p-61f && fabsf(x) < 0x1p62f;
}

static inline bool pt_scalar64(double x)
{
    return fabs(x) >= 0x1p-510 && fabs(x) < 0x1p511;
}

/* UCOMISD does not round. Only normal finite operands take this path.
 * Let QEMU handle NaNs, signed zeros, denormals and all exceptions. */
void helper_pt_ucomisd(CPUX86State *env, ZMMReg *d, ZMMReg *s)
{
    double a, b;
    memcpy(&a, &d->ZMM_Q(0), sizeof(a));
    memcpy(&b, &s->ZMM_Q(0), sizeof(b));
    if (likely(pt_scalar64(a) && pt_scalar64(b))) {
        CC_SRC = a < b ? CC_C : (a == b ? CC_Z : 0);
        CC_OP = CC_OP_EFLAGS;
        return;
    }
    helper_ucomisd(env, d, s);
}

#define PT_SCALAR(name, op, width, type, field)                           \
void helper_pt_##name(CPUX86State *env, ZMMReg *d, ZMMReg *v, ZMMReg *s) \
{                                                                         \
    type a, b, c;                                                          \
    memcpy(&a, &v->field(0), sizeof(a));                                  \
    memcpy(&b, &s->field(0), sizeof(b));                                  \
    if (likely(pt_fp_ready(&env->sse_status) && d == v &&                  \
               pt_scalar##width(a) && pt_scalar##width(b))) {              \
        c = a op b;                                                        \
        memcpy(&d->field(0), &c, sizeof(c));                               \
        return;                                                            \
    }                                                                      \
    helper_##name(env, d, v, s);                                           \
}

#define PT_PACKED(name, op, width, type, lanes)                            \
void helper_pt_##name(CPUX86State *env, ZMMReg *d, ZMMReg *v, ZMMReg *s) \
{                                                                         \
    typedef type Vector __attribute__((vector_size(16)));                  \
    uint##width##_t x[lanes], y[lanes];                                   \
    Vector a, b, c;                                                        \
    if (unlikely(!pt_fp_ready(&env->sse_status))) {                        \
        goto slow;                                                         \
    }                                                                      \
    memcpy(x, v, 16);                                                      \
    memcpy(y, s, 16);                                                      \
    if (unlikely(!pt_packed##width(x, y))) {                               \
        goto slow;                                                         \
    }                                                                      \
    memcpy(&a, x, 16);                                                     \
    memcpy(&b, y, 16);                                                     \
    c = a op b;                                                            \
    memcpy(d, &c, 16);                                                     \
    return;                                                                \
slow:                                                                      \
    helper_##name(env, d, v, s);                                           \
}

#define PT_FP(name, op)                              \
    PT_SCALAR(name##ss, op, 32, float, ZMM_L)        \
    PT_SCALAR(name##sd, op, 64, double, ZMM_Q)       \
    PT_PACKED(name##ps_xmm, op, 32, float, 4)        \
    PT_PACKED(name##pd_xmm, op, 64, double, 2)
PT_FP(add, +)
PT_FP(sub, -)
PT_FP(mul, *)
#undef PT_FP
#undef PT_PACKED
#undef PT_SCALAR
#endif
