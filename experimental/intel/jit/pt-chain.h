// SPDX-License-Identifier: GPL-2.0-or-later
// Included in the private AArch64 x86 translator after operand validation.
static int pt_xmm_slot(TCGArg off)
{
    TCGArg delta = off - offsetof(CPUX86State, xmm_regs);
    if (delta >= 16 * sizeof(ZMMReg) || delta % sizeof(ZMMReg)) {
        return -1;
    }
    return delta / sizeof(ZMMReg);
}

static TCGv_vec pt_value(DisasContext *s, int reg, bool input)
{
    TCGv_vec v = s->pt_values[reg];
    if (!v) {
        s->pt_values[reg] = v = tcg_temp_new_vec(TCG_TYPE_V128);
    }
    if (input && !(s->pt_live & (1u << reg))) {
        tcg_gen_ld_vec(v, tcg_env, offsetof(CPUX86State, xmm_regs[reg]));
    }
    s->pt_live |= 1u << reg;
    return v;
}

static void pt_chain_emit(DisasContext *s, unsigned code, TCGArg dst,
                          TCGArg lhs, TCGArg rhs)
{
    int d = pt_xmm_slot(dst), a = pt_xmm_slot(lhs), b = pt_xmm_slot(rhs);
    if (!(s->pt_paths & 2) || d < 0 || a < 0 || b < 0 ||
        tcg_last_op() != s->base.insn_start || !s->jmp_opt) {
        s->pt_end = NULL;
        tcg_gen_pt_xmm(code, dst, lhs, rhs);
        return;
    }
    // An instruction marker must be the only intervening op. Any helper,
    // memory access, branch, instrumented instruction or partial write
    // breaks the chain. Every instruction still retires its complete XMM.
    if (!s->pt_end || s->prev_insn_end != s->pt_end) {
        s->pt_live = 0;
    }
    TCGv_vec x = pt_value(s, a, true);
    TCGv_vec y = pt_value(s, b, true);
    TCGv_vec z = pt_value(s, d, false);
    TCGOp *op = tcg_emit_op(INDEX_op_aa64_pt_xmm_vec, 4);
    TCGOP_TYPE(op) = TCG_TYPE_V128;
    TCGOP_VECE(op) = MO_8;
    op->args[0] = tcgv_vec_arg(z);
    op->args[1] = tcgv_vec_arg(x);
    op->args[2] = tcgv_vec_arg(y);
    op->args[3] = code;
    tcg_gen_st_vec(z, tcg_env, dst);
    s->pt_end = tcg_last_op();
}
