// SPDX-License-Identifier: GPL-2.0-or-later
// Included by the private AArch64 translator after x86 operand decoding.

static void pt_guard_scalar(int offset, TCGLabel *slow)
{
    TCGv_i32 x = tcg_temp_new_i32();
    tcg_gen_ld_i32(x, tcg_env, offset + 4);
    tcg_gen_extract_i32(x, x, 20, 11);
    tcg_gen_subi_i32(x, x, 513);
    tcg_gen_brcondi_i32(TCG_COND_GEU, x, 1021, slow);
}

static bool pt_emit_scalar(DisasContext *s, X86DecodedInsn *decode,
                           unsigned code, SSEFunc_0_eppp fallback)
{
    int a = vector_reg_offset(&decode->op[1]);
    int b = vector_reg_offset(&decode->op[2]);
    if (a != vector_reg_offset(&decode->op[0])) {
        return false;
    }

    // The decoder has already completed any faultable guest load into
    // xmm_t0. Only read CPU state here, including on the slow branch.
    TCGLabel *slow = gen_new_label(), *done = gen_new_label();
    TCGv_i32 status = tcg_temp_new_i32();
    QEMU_BUILD_BUG_ON(offsetof(float_status, float_rounding_mode) !=
                      offsetof(float_status, float_exception_flags) + 2);
    QEMU_BUILD_BUG_ON(sizeof(FloatRoundMode) != 1 || float_round_nearest_even != 0);
    tcg_gen_ld_i32(status, tcg_env, offsetof(CPUX86State, sse_status.float_exception_flags));
    tcg_gen_andi_i32(status, status, 0xff0000 | float_flag_inexact);
    tcg_gen_brcondi_i32(TCG_COND_NE, status, float_flag_inexact, slow);

    // Same bounds as pt-sse-fp.h. With sticky inexact and nearest-even
    // these normal operands cannot change MXCSR, even on cancellation.
    pt_guard_scalar(a, slow);
    if (b != a) {
        pt_guard_scalar(b, slow);
    }
    if (s->pt_paths & 16) {
        gen_helper_pt_region_before(tcg_env, OP_PTR1, OP_PTR2, tcg_constant_i32(code));
    }
    // Store just the low lane. A full XMM merge adds a dependency
    // through INS and rewrites eight bytes untouched by legacy SSE2.
    TCGv_vec x = tcg_temp_new_vec(TCG_TYPE_V64);
    TCGv_vec y = tcg_temp_new_vec(TCG_TYPE_V64);
    tcg_gen_ld_vec(x, tcg_env, a);
    tcg_gen_ld_vec(y, tcg_env, b);
    TCGOp *op = tcg_emit_op(INDEX_op_aa64_pt_sd_vec, 4);
    TCGOP_TYPE(op) = TCG_TYPE_V64;
    TCGOP_VECE(op) = MO_64;
    op->args[0] = tcgv_vec_arg(x);
    op->args[1] = tcgv_vec_arg(x);
    op->args[2] = tcgv_vec_arg(y);
    op->args[3] = code;
    tcg_gen_st_vec(x, tcg_env, a);
    if (s->pt_paths & 16) {
        gen_helper_pt_region_after(OP_PTR0);
    }
    tcg_gen_br(done);
    gen_set_label(slow);
    // Do not reuse op_ptr temporaries defined only on the fast branch.
    TCGv_ptr left = tcg_temp_new_ptr(), right = tcg_temp_new_ptr();
    tcg_gen_addi_ptr(left, tcg_env, a);
    tcg_gen_addi_ptr(right, tcg_env, b);
    fallback(tcg_env, left, left, right);
    gen_set_label(done);
    s->pt_end = NULL;
    return true;
}
