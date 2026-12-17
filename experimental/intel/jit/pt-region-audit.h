// SPDX-License-Identifier: GPL-2.0-or-later
// Diagnostic builds can compare each executed scalar instruction with the
// original helper, including the lanes above the result and sticky flags.

static __thread ZMMReg pt_expected;
static __thread unsigned pt_scalar_code;

void helper_pt_region_before(CPUX86State *env, ZMMReg *a, ZMMReg *b, uint32_t code)
{
    float_status saved = env->sse_status;
    pt_scalar_code = code;
    memcpy(&pt_expected, a, 16);
    switch (code) {
    case 0x58: helper_addsd(env, &pt_expected, &pt_expected, b); break;
    case 0x59: helper_mulsd(env, &pt_expected, &pt_expected, b); break;
    case 0x5c: helper_subsd(env, &pt_expected, &pt_expected, b); break;
    default: g_assert_not_reached();
    }
    if (saved.float_exception_flags != env->sse_status.float_exception_flags) {
        fprintf(stderr, "pt-region unexpected flags op=%x\n", code);
        abort();
    }
    env->sse_status = saved;
}

void helper_pt_region_after(ZMMReg *d)
{
    static __thread uint64_t count;
    if (memcmp(&pt_expected, d, 16)) {
        fprintf(stderr, "pt-region result mismatch op=%x\n", pt_scalar_code);
        abort();
    }
    count++;
    if ((count & (count - 1)) == 0) {
        fprintf(stderr, "pt-region verified sd count=%" PRIu64 "\n", count);
    }
}
