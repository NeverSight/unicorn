/*
 * RISC-V translation routines for the Zawrs, Zicond, Zimop, Zcmop, Zicbom,
 * Zicboz, Zcb, Zfa and Zfhmin extensions, from upstream QEMU's
 * trans_rvzawrs.c.inc, trans_rvzicond.c.inc, trans_rvzimop.c.inc,
 * trans_rvzcmop.c.inc, trans_rvzicbo.c.inc, trans_rvzce.c.inc,
 * trans_rvzfa.c.inc and trans_rvzfh.c.inc.
 *
 * Adapted by NeverD contributors, 2026-12-23: this port's TCG interfaces;
 * CBO.ZERO stores through the ordinary memory path, so that memory hooks
 * and unmapped memory behave as for any store, and the cache-block
 * management instructions check no access, as cache maintenance by address
 * does on this port's other targets; the half-precision Zfa instructions,
 * which need Zfh, are left out.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2 or later, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/* The cache block that CBO.ZERO clears, as on upstream QEMU's models. */
#define RISCV_CBO_BLOCK_SIZE 64

#define REQUIRE_EXT_FLAG(ctx, flag) do { \
    if (!(ctx)->flag) {                  \
        return false;                    \
    }                                    \
} while (0)

/* Zawrs: the stall may end at any time, so WRS.STO and WRS.NTO, after the
   checks WRS.NTO makes, clear the reservation and end the block. */
static bool gen_wrs(DisasContext *ctx, bool nto)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;

    REQUIRE_EXT_FLAG(ctx, ext_zawrs);
    if (nto) {
        gen_helper_wrs_nto(tcg_ctx, tcg_ctx->cpu_env);
    }
    tcg_gen_movi_tl(tcg_ctx, tcg_ctx->load_res, -1);
    tcg_gen_movi_tl(tcg_ctx, tcg_ctx->cpu_pc, ctx->pc_succ_insn);
    exit_tb(ctx);
    ctx->base.is_jmp = DISAS_NORETURN;
    return true;
}

static bool trans_wrs_nto(DisasContext *ctx, arg_wrs_nto *a)
{
    return gen_wrs(ctx, true);
}

static bool trans_wrs_sto(DisasContext *ctx, arg_wrs_sto *a)
{
    return gen_wrs(ctx, false);
}

/* Zicond: rd is rs1, or zero when rs2 is zero (EQZ) or nonzero (NEZ). */
static bool gen_czero(DisasContext *ctx, arg_r *a, TCGCond cond)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv src1 = tcg_temp_new(tcg_ctx);
    TCGv src2 = tcg_temp_new(tcg_ctx);
    TCGv zero = tcg_const_tl(tcg_ctx, 0);

    gen_get_gpr(tcg_ctx, src1, a->rs1);
    gen_get_gpr(tcg_ctx, src2, a->rs2);
    tcg_gen_movcond_tl(tcg_ctx, cond, src1, src2, zero, zero, src1);
    gen_set_gpr(tcg_ctx, a->rd, src1);
    tcg_temp_free(tcg_ctx, src1);
    tcg_temp_free(tcg_ctx, src2);
    tcg_temp_free(tcg_ctx, zero);
    return true;
}

static bool trans_czero_eqz(DisasContext *ctx, arg_czero_eqz *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zicond);
    return gen_czero(ctx, a, TCG_COND_EQ);
}

static bool trans_czero_nez(DisasContext *ctx, arg_czero_nez *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zicond);
    return gen_czero(ctx, a, TCG_COND_NE);
}

/* Zimop: without an extension that redefines them, the may-be-operations
   write 0 to rd. */
static bool gen_mop(DisasContext *ctx, int rd)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv zero = tcg_const_tl(tcg_ctx, 0);

    gen_set_gpr(tcg_ctx, rd, zero);
    tcg_temp_free(tcg_ctx, zero);
    return true;
}

static bool trans_mop_r_n(DisasContext *ctx, arg_mop_r_n *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zimop);
    return gen_mop(ctx, a->rd);
}

static bool trans_mop_rr_n(DisasContext *ctx, arg_mop_rr_n *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zimop);
    return gen_mop(ctx, a->rd);
}

/* Zcmop: the compressed may-be-operations write nothing. */
static bool trans_c_mop_n(DisasContext *ctx, arg_c_mop_n *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcmop);
    return true;
}

/* Zicbom: there is no cache to clean, flush or invalidate. */
static bool trans_cbo_clean(DisasContext *ctx, arg_cbo_clean *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zicbom);
    return true;
}

static bool trans_cbo_flush(DisasContext *ctx, arg_cbo_flush *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zicbom);
    return true;
}

static bool trans_cbo_inval(DisasContext *ctx, arg_cbo_inval *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zicbom);
    return true;
}

/* Zicboz: zero the aligned cache block that holds the address in rs1. */
static bool trans_cbo_zero(DisasContext *ctx, arg_cbo_zero *a)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv addr;
    TCGv_i64 zero;

    REQUIRE_EXT_FLAG(ctx, ext_zicboz);
    addr = tcg_temp_new(tcg_ctx);
    zero = tcg_const_i64(tcg_ctx, 0);
    gen_get_gpr(tcg_ctx, addr, a->rs1);
    tcg_gen_andi_tl(tcg_ctx, addr, addr, ~(target_ulong)(RISCV_CBO_BLOCK_SIZE - 1));
    for (int i = 0; i < RISCV_CBO_BLOCK_SIZE; i += 8) {
        tcg_gen_qemu_st_i64(tcg_ctx, zero, addr, ctx->mem_idx, MO_TEQ);
        if (i + 8 < RISCV_CBO_BLOCK_SIZE) {
            tcg_gen_addi_tl(tcg_ctx, addr, addr, 8);
        }
    }
    tcg_temp_free(tcg_ctx, addr);
    tcg_temp_free_i64(tcg_ctx, zero);
    return true;
}

/* Zcb */
static void gen_not_tl(TCGContext *s, TCGv ret, TCGv arg)
{
    tcg_gen_not_tl(s, ret, arg);
}

static void gen_zext_b(TCGContext *s, TCGv ret, TCGv arg)
{
    tcg_gen_ext8u_tl(s, ret, arg);
}

#ifdef TARGET_RISCV64
static void gen_zext_w(TCGContext *s, TCGv ret, TCGv arg)
{
    tcg_gen_ext32u_tl(s, ret, arg);
}
#endif

static bool trans_c_zext_b(DisasContext *ctx, arg_c_zext_b *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    return gen_unary(ctx, a, gen_zext_b);
}

static bool trans_c_sext_b(DisasContext *ctx, arg_c_sext_b *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    REQUIRE_EXT_FLAG(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_ext8s_tl);
}

static bool trans_c_zext_h(DisasContext *ctx, arg_c_zext_h *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    REQUIRE_EXT_FLAG(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_ext16u_tl);
}

static bool trans_c_sext_h(DisasContext *ctx, arg_c_sext_h *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    REQUIRE_EXT_FLAG(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_ext16s_tl);
}

static bool trans_c_zext_w(DisasContext *ctx, arg_c_zext_w *a)
{
#ifdef TARGET_RISCV64
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    REQUIRE_EXT_FLAG(ctx, ext_zba);
    return gen_unary(ctx, a, gen_zext_w);
#else
    return false;
#endif
}

static bool trans_c_not(DisasContext *ctx, arg_c_not *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    return gen_unary(ctx, a, gen_not_tl);
}

static bool trans_c_mul(DisasContext *ctx, arg_c_mul *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    if (!has_ext(ctx, RVM)) {
        return false;
    }
    return gen_arith(ctx->uc->tcg_ctx, a, tcg_gen_mul_tl);
}

static bool trans_c_lbu(DisasContext *ctx, arg_c_lbu *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    return gen_load(ctx, a, MO_UB);
}

static bool trans_c_lhu(DisasContext *ctx, arg_c_lhu *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    return gen_load(ctx, a, MO_TEUW);
}

static bool trans_c_lh(DisasContext *ctx, arg_c_lh *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    return gen_load(ctx, a, MO_TESW);
}

static bool trans_c_sb(DisasContext *ctx, arg_c_sb *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    return gen_store(ctx, a, MO_UB);
}

static bool trans_c_sh(DisasContext *ctx, arg_c_sh *a)
{
    REQUIRE_EXT_FLAG(ctx, ext_zcb);
    return gen_store(ctx, a, MO_TEUW);
}

/* Zfa, single and double precision */
static const uint32_t fli_s_table[32] = {
    0xbf800000, /* -1.0 */
    0x00800000, /* minimum positive normal */
    0x37800000, 0x38000000, 0x3b800000, 0x3c000000, /* 2^-16, -15, -8, -7 */
    0x3d800000, 0x3e000000, /* 2^-4, 2^-3 */
    0x3e800000, 0x3ea00000, 0x3ec00000, 0x3ee00000, /* 0.25 to 0.4375 */
    0x3f000000, 0x3f200000, 0x3f400000, 0x3f600000, /* 0.5 to 0.875 */
    0x3f800000, 0x3fa00000, 0x3fc00000, 0x3fe00000, /* 1.0 to 1.75 */
    0x40000000, 0x40200000, 0x40400000, 0x40800000, /* 2, 2.5, 3, 4 */
    0x41000000, 0x41800000, 0x43000000, 0x43800000, /* 8, 16, 2^7, 2^8 */
    0x47000000, 0x47800000, /* 2^15, 2^16 */
    0x7f800000, /* +infinity */
    0x7fc00000, /* canonical NaN */
};

static const uint64_t fli_d_table[32] = {
    0xbff0000000000000ULL, 0x0010000000000000ULL,
    0x3ef0000000000000ULL, 0x3f00000000000000ULL,
    0x3f70000000000000ULL, 0x3f80000000000000ULL,
    0x3fb0000000000000ULL, 0x3fc0000000000000ULL,
    0x3fd0000000000000ULL, 0x3fd4000000000000ULL,
    0x3fd8000000000000ULL, 0x3fdc000000000000ULL,
    0x3fe0000000000000ULL, 0x3fe4000000000000ULL,
    0x3fe8000000000000ULL, 0x3fec000000000000ULL,
    0x3ff0000000000000ULL, 0x3ff4000000000000ULL,
    0x3ff8000000000000ULL, 0x3ffc000000000000ULL,
    0x4000000000000000ULL, 0x4004000000000000ULL,
    0x4008000000000000ULL, 0x4010000000000000ULL,
    0x4020000000000000ULL, 0x4030000000000000ULL,
    0x4060000000000000ULL, 0x4070000000000000ULL,
    0x40e0000000000000ULL, 0x40f0000000000000ULL,
    0x7ff0000000000000ULL, 0x7ff8000000000000ULL,
};

static bool trans_fli_s(DisasContext *ctx, arg_fli_s *a)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;

    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVF);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    tcg_gen_movi_i64(tcg_ctx, tcg_ctx->cpu_fpr[a->rd],
                     RISCV_NANBOX32_MASK | fli_s_table[a->rs1]);
    mark_fs_dirty(ctx);
    return true;
}

static bool trans_fli_d(DisasContext *ctx, arg_fli_d *a)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;

    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVD);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    tcg_gen_movi_i64(tcg_ctx, tcg_ctx->cpu_fpr[a->rd], fli_d_table[a->rs1]);
    mark_fs_dirty(ctx);
    return true;
}

typedef void gen_fp2_helper(TCGContext *, TCGv_i64, TCGv_ptr, TCGv_i64,
                            TCGv_i64);
typedef void gen_fp1_helper(TCGContext *, TCGv_i64, TCGv_ptr, TCGv_i64);
typedef void gen_fpcmp_helper(TCGContext *, TCGv, TCGv_ptr, TCGv_i64,
                              TCGv_i64);

/* rd = op(rs1, rs2) in floating-point registers */
static bool gen_zfa_fp2(DisasContext *ctx, arg_r *a, int ext,
                        gen_fp2_helper *gen)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;

    REQUIRE_FPU;
    REQUIRE_EXT(ctx, ext);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    gen(tcg_ctx, tcg_ctx->cpu_fpr[a->rd], tcg_ctx->cpu_env,
        tcg_ctx->cpu_fpr[a->rs1], tcg_ctx->cpu_fpr[a->rs2]);
    mark_fs_dirty(ctx);
    return true;
}

static bool trans_fminm_s(DisasContext *ctx, arg_fminm_s *a)
{
    return gen_zfa_fp2(ctx, a, RVF, gen_helper_fminm_s);
}

static bool trans_fmaxm_s(DisasContext *ctx, arg_fmaxm_s *a)
{
    return gen_zfa_fp2(ctx, a, RVF, gen_helper_fmaxm_s);
}

static bool trans_fminm_d(DisasContext *ctx, arg_fminm_d *a)
{
    return gen_zfa_fp2(ctx, a, RVD, gen_helper_fminm_d);
}

static bool trans_fmaxm_d(DisasContext *ctx, arg_fmaxm_d *a)
{
    return gen_zfa_fp2(ctx, a, RVD, gen_helper_fmaxm_d);
}

/* rd = op(rs1) with the rounding mode the instruction names */
static bool gen_fp1_rm(DisasContext *ctx, arg_frm2 *a, gen_fp1_helper *gen)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;

    gen_set_rm(ctx, a->rm);
    gen(tcg_ctx, tcg_ctx->cpu_fpr[a->rd], tcg_ctx->cpu_env,
        tcg_ctx->cpu_fpr[a->rs1]);
    mark_fs_dirty(ctx);
    return true;
}

static bool trans_fround_s(DisasContext *ctx, arg_fround_s *a)
{
    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVF);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    return gen_fp1_rm(ctx, a, gen_helper_fround_s);
}

static bool trans_froundnx_s(DisasContext *ctx, arg_froundnx_s *a)
{
    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVF);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    return gen_fp1_rm(ctx, a, gen_helper_froundnx_s);
}

static bool trans_fround_d(DisasContext *ctx, arg_fround_d *a)
{
    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVD);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    return gen_fp1_rm(ctx, a, gen_helper_fround_d);
}

static bool trans_froundnx_d(DisasContext *ctx, arg_froundnx_d *a)
{
    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVD);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    return gen_fp1_rm(ctx, a, gen_helper_froundnx_d);
}

static bool trans_fcvtmod_w_d(DisasContext *ctx, arg_fcvtmod_w_d *a)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv_i64 t1;
    TCGv t0;

    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVD);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    t0 = tcg_temp_new(tcg_ctx);
    t1 = tcg_temp_new_i64(tcg_ctx);
    gen_helper_fcvtmod_w_d(tcg_ctx, t1, tcg_ctx->cpu_env,
                           tcg_ctx->cpu_fpr[a->rs1]);
    tcg_gen_trunc_i64_tl(tcg_ctx, t0, t1);
    gen_set_gpr(tcg_ctx, a->rd, t0);
    tcg_temp_free(tcg_ctx, t0);
    tcg_temp_free_i64(tcg_ctx, t1);
    return true;
}

/* The upper half of a double, and a double from two registers, on RV32 */
static bool trans_fmvh_x_d(DisasContext *ctx, arg_fmvh_x_d *a)
{
#ifdef TARGET_RISCV32
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv t0;

    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVD);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    t0 = tcg_temp_new(tcg_ctx);
    tcg_gen_extrh_i64_i32(tcg_ctx, t0, tcg_ctx->cpu_fpr[a->rs1]);
    gen_set_gpr(tcg_ctx, a->rd, t0);
    tcg_temp_free(tcg_ctx, t0);
    return true;
#else
    return false;
#endif
}

static bool trans_fmvp_d_x(DisasContext *ctx, arg_fmvp_d_x *a)
{
#ifdef TARGET_RISCV32
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv lo, hi;

    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVD);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    lo = tcg_temp_new(tcg_ctx);
    hi = tcg_temp_new(tcg_ctx);
    gen_get_gpr(tcg_ctx, lo, a->rs1);
    gen_get_gpr(tcg_ctx, hi, a->rs2);
    tcg_gen_concat_i32_i64(tcg_ctx, tcg_ctx->cpu_fpr[a->rd], lo, hi);
    tcg_temp_free(tcg_ctx, lo);
    tcg_temp_free(tcg_ctx, hi);
    mark_fs_dirty(ctx);
    return true;
#else
    return false;
#endif
}

/* rd = comparison(rs1, rs2) of floating-point registers */
static bool gen_zfa_cmp(DisasContext *ctx, arg_r *a, int ext,
                        gen_fpcmp_helper *gen)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv t0;

    REQUIRE_FPU;
    REQUIRE_EXT(ctx, ext);
    REQUIRE_EXT_FLAG(ctx, ext_zfa);
    t0 = tcg_temp_new(tcg_ctx);
    gen(tcg_ctx, t0, tcg_ctx->cpu_env, tcg_ctx->cpu_fpr[a->rs1],
        tcg_ctx->cpu_fpr[a->rs2]);
    gen_set_gpr(tcg_ctx, a->rd, t0);
    tcg_temp_free(tcg_ctx, t0);
    return true;
}

static bool trans_fleq_s(DisasContext *ctx, arg_fleq_s *a)
{
    return gen_zfa_cmp(ctx, a, RVF, gen_helper_fleq_s);
}

static bool trans_fltq_s(DisasContext *ctx, arg_fltq_s *a)
{
    return gen_zfa_cmp(ctx, a, RVF, gen_helper_fltq_s);
}

static bool trans_fleq_d(DisasContext *ctx, arg_fleq_d *a)
{
    return gen_zfa_cmp(ctx, a, RVD, gen_helper_fleq_d);
}

static bool trans_fltq_d(DisasContext *ctx, arg_fltq_d *a)
{
    return gen_zfa_cmp(ctx, a, RVD, gen_helper_fltq_d);
}

/* Zfhmin: half-precision loads, stores, moves and conversions, which
   NaN-box the half-precision value in the 64-bit register. */
#define RISCV_NANBOX16_MASK UINT64_C(0xffffffffffff0000)

static bool trans_flh(DisasContext *ctx, arg_flh *a)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv t0;

    REQUIRE_FPU;
    REQUIRE_EXT_FLAG(ctx, ext_zfhmin);
    t0 = tcg_temp_new(tcg_ctx);
    gen_get_gpr(tcg_ctx, t0, a->rs1);
    tcg_gen_addi_tl(tcg_ctx, t0, t0, a->imm);
    tcg_gen_qemu_ld_i64(tcg_ctx, tcg_ctx->cpu_fpr[a->rd], t0, ctx->mem_idx,
                        MO_TEUW);
    tcg_gen_ori_i64(tcg_ctx, tcg_ctx->cpu_fpr[a->rd],
                    tcg_ctx->cpu_fpr[a->rd], RISCV_NANBOX16_MASK);
    tcg_temp_free(tcg_ctx, t0);
    mark_fs_dirty(ctx);
    return true;
}

static bool trans_fsh(DisasContext *ctx, arg_fsh *a)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv t0;

    REQUIRE_FPU;
    REQUIRE_EXT_FLAG(ctx, ext_zfhmin);
    t0 = tcg_temp_new(tcg_ctx);
    gen_get_gpr(tcg_ctx, t0, a->rs1);
    tcg_gen_addi_tl(tcg_ctx, t0, t0, a->imm);
    tcg_gen_qemu_st_i64(tcg_ctx, tcg_ctx->cpu_fpr[a->rs2], t0, ctx->mem_idx,
                        MO_TEUW);
    tcg_temp_free(tcg_ctx, t0);
    return true;
}

static bool trans_fmv_x_h(DisasContext *ctx, arg_fmv_x_h *a)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv t0;

    REQUIRE_FPU;
    REQUIRE_EXT_FLAG(ctx, ext_zfhmin);
    t0 = tcg_temp_new(tcg_ctx);
    tcg_gen_trunc_i64_tl(tcg_ctx, t0, tcg_ctx->cpu_fpr[a->rs1]);
    tcg_gen_ext16s_tl(tcg_ctx, t0, t0);
    gen_set_gpr(tcg_ctx, a->rd, t0);
    tcg_temp_free(tcg_ctx, t0);
    return true;
}

static bool trans_fmv_h_x(DisasContext *ctx, arg_fmv_h_x *a)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv t0;

    REQUIRE_FPU;
    REQUIRE_EXT_FLAG(ctx, ext_zfhmin);
    t0 = tcg_temp_new(tcg_ctx);
    gen_get_gpr(tcg_ctx, t0, a->rs1);
    tcg_gen_extu_tl_i64(tcg_ctx, tcg_ctx->cpu_fpr[a->rd], t0);
    tcg_gen_ori_i64(tcg_ctx, tcg_ctx->cpu_fpr[a->rd],
                    tcg_ctx->cpu_fpr[a->rd], RISCV_NANBOX16_MASK);
    tcg_temp_free(tcg_ctx, t0);
    mark_fs_dirty(ctx);
    return true;
}

static bool trans_fcvt_s_h(DisasContext *ctx, arg_fcvt_s_h *a)
{
    REQUIRE_FPU;
    REQUIRE_EXT_FLAG(ctx, ext_zfhmin);
    return gen_fp1_rm(ctx, a, gen_helper_fcvt_s_h);
}

static bool trans_fcvt_h_s(DisasContext *ctx, arg_fcvt_h_s *a)
{
    REQUIRE_FPU;
    REQUIRE_EXT_FLAG(ctx, ext_zfhmin);
    return gen_fp1_rm(ctx, a, gen_helper_fcvt_h_s);
}

static bool trans_fcvt_d_h(DisasContext *ctx, arg_fcvt_d_h *a)
{
    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVD);
    REQUIRE_EXT_FLAG(ctx, ext_zfhmin);
    return gen_fp1_rm(ctx, a, gen_helper_fcvt_d_h);
}

static bool trans_fcvt_h_d(DisasContext *ctx, arg_fcvt_h_d *a)
{
    REQUIRE_FPU;
    REQUIRE_EXT(ctx, RVD);
    REQUIRE_EXT_FLAG(ctx, ext_zfhmin);
    return gen_fp1_rm(ctx, a, gen_helper_fcvt_h_d);
}
