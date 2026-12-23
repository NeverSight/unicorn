/*
 * RISC-V translation routines for the Zba, Zbb, Zbc and Zbs extensions,
 * from upstream QEMU's target/riscv/insn_trans/trans_rvb.c.inc.
 *
 * Copyright (c) 2020 Kito Cheng, kito.cheng@sifive.com
 * Copyright (c) 2020 Frank Chang, frank.chang@sifive.com
 * Copyright (c) 2021 Philipp Tomsich, philipp.tomsich@vrull.eu
 *
 * Adapted by NeverD contributors, 2026-12-23: to this port's translator,
 * without the Zbk* subsets.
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

#define REQUIRE_ZB(ctx, ext) do {   \
    if (!(ctx)->ext) {              \
        return false;               \
    }                               \
} while (0)

static bool gen_unary(DisasContext *ctx, arg_r2 *a,
                      void (*func)(TCGContext *, TCGv, TCGv))
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv t = tcg_temp_new(tcg_ctx);

    gen_get_gpr(tcg_ctx, t, a->rs1);
    func(tcg_ctx, t, t);
    gen_set_gpr(tcg_ctx, a->rd, t);
    tcg_temp_free(tcg_ctx, t);
    return true;
}

/* rs1 with an immediate; a shift amount of XLEN or more is reserved. */
static bool gen_unary_imm(DisasContext *ctx, arg_shift *a,
                          void (*func)(TCGContext *, TCGv, TCGv, int))
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv t;

    if (a->shamt >= TARGET_LONG_BITS) {
        return false;
    }
    t = tcg_temp_new(tcg_ctx);
    gen_get_gpr(tcg_ctx, t, a->rs1);
    func(tcg_ctx, t, t, a->shamt);
    gen_set_gpr(tcg_ctx, a->rd, t);
    tcg_temp_free(tcg_ctx, t);
    return true;
}

/* Zba */

#define GEN_SHADD(SHAMT)                                                   \
static void gen_sh##SHAMT##add(TCGContext *s, TCGv ret, TCGv arg1,         \
                               TCGv arg2)                                  \
{                                                                          \
    TCGv t = tcg_temp_new(s);                                              \
    tcg_gen_shli_tl(s, t, arg1, SHAMT);                                    \
    tcg_gen_add_tl(s, ret, t, arg2);                                       \
    tcg_temp_free(s, t);                                                   \
}                                                                          \
static bool trans_sh##SHAMT##add(DisasContext *ctx, arg_sh##SHAMT##add *a) \
{                                                                          \
    REQUIRE_ZB(ctx, ext_zba);                                              \
    return gen_arith(ctx->uc->tcg_ctx, a, gen_sh##SHAMT##add);             \
}

GEN_SHADD(1)
GEN_SHADD(2)
GEN_SHADD(3)

#ifdef TARGET_RISCV64
#define GEN_SHADD_UW(SHAMT)                                                \
static void gen_sh##SHAMT##add_uw(TCGContext *s, TCGv ret, TCGv arg1,      \
                                  TCGv arg2)                               \
{                                                                          \
    TCGv t = tcg_temp_new(s);                                              \
    tcg_gen_ext32u_tl(s, t, arg1);                                         \
    tcg_gen_shli_tl(s, t, t, SHAMT);                                       \
    tcg_gen_add_tl(s, ret, t, arg2);                                       \
    tcg_temp_free(s, t);                                                   \
}                                                                          \
static bool trans_sh##SHAMT##add_uw(DisasContext *ctx,                     \
                                    arg_sh##SHAMT##add_uw *a)              \
{                                                                          \
    REQUIRE_ZB(ctx, ext_zba);                                              \
    return gen_arith(ctx->uc->tcg_ctx, a, gen_sh##SHAMT##add_uw);          \
}

GEN_SHADD_UW(1)
GEN_SHADD_UW(2)
GEN_SHADD_UW(3)

static void gen_add_uw(TCGContext *s, TCGv ret, TCGv arg1, TCGv arg2)
{
    TCGv t = tcg_temp_new(s);
    tcg_gen_ext32u_tl(s, t, arg1);
    tcg_gen_add_tl(s, ret, t, arg2);
    tcg_temp_free(s, t);
}

static bool trans_add_uw(DisasContext *ctx, arg_add_uw *a)
{
    REQUIRE_ZB(ctx, ext_zba);
    return gen_arith(ctx->uc->tcg_ctx, a, gen_add_uw);
}

static void gen_slli_uw(TCGContext *s, TCGv ret, TCGv arg1, int shamt)
{
    tcg_gen_ext32u_tl(s, ret, arg1);
    tcg_gen_shli_tl(s, ret, ret, shamt);
}

static bool trans_slli_uw(DisasContext *ctx, arg_slli_uw *a)
{
    REQUIRE_ZB(ctx, ext_zba);
    return gen_unary_imm(ctx, a, gen_slli_uw);
}
#endif

/* Zbb */

static bool trans_andn(DisasContext *ctx, arg_andn *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_arith(ctx->uc->tcg_ctx, a, tcg_gen_andc_tl);
}

static bool trans_orn(DisasContext *ctx, arg_orn *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_arith(ctx->uc->tcg_ctx, a, tcg_gen_orc_tl);
}

static bool trans_xnor(DisasContext *ctx, arg_xnor *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_arith(ctx->uc->tcg_ctx, a, tcg_gen_eqv_tl);
}

static bool trans_min(DisasContext *ctx, arg_min *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_arith(ctx->uc->tcg_ctx, a, tcg_gen_smin_tl);
}

static bool trans_max(DisasContext *ctx, arg_max *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_arith(ctx->uc->tcg_ctx, a, tcg_gen_smax_tl);
}

static bool trans_minu(DisasContext *ctx, arg_minu *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_arith(ctx->uc->tcg_ctx, a, tcg_gen_umin_tl);
}

static bool trans_maxu(DisasContext *ctx, arg_maxu *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_arith(ctx->uc->tcg_ctx, a, tcg_gen_umax_tl);
}

static bool trans_rol(DisasContext *ctx, arg_rol *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_shift(ctx, a, tcg_gen_rotl_tl);
}

static bool trans_ror(DisasContext *ctx, arg_ror *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_shift(ctx, a, tcg_gen_rotr_tl);
}

static void gen_rori(TCGContext *s, TCGv ret, TCGv arg1, int shamt)
{
    tcg_gen_rotri_tl(s, ret, arg1, shamt);
}

static bool trans_rori(DisasContext *ctx, arg_rori *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary_imm(ctx, a, gen_rori);
}

static void gen_clz(TCGContext *s, TCGv ret, TCGv arg1)
{
    tcg_gen_clzi_tl(s, ret, arg1, TARGET_LONG_BITS);
}

static bool trans_clz(DisasContext *ctx, arg_clz *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, gen_clz);
}

static void gen_ctz(TCGContext *s, TCGv ret, TCGv arg1)
{
    tcg_gen_ctzi_tl(s, ret, arg1, TARGET_LONG_BITS);
}

static bool trans_ctz(DisasContext *ctx, arg_ctz *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, gen_ctz);
}

static bool trans_cpop(DisasContext *ctx, arg_cpop *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_ctpop_tl);
}

static bool trans_sext_b(DisasContext *ctx, arg_sext_b *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_ext8s_tl);
}

static bool trans_sext_h(DisasContext *ctx, arg_sext_h *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_ext16s_tl);
}

/* Each byte becomes 0xff if it is not zero, 0 if it is. */
static void gen_orc_b(TCGContext *s, TCGv ret, TCGv source1)
{
    TCGv tmp = tcg_temp_new(s);
    TCGv low7 = tcg_const_tl(s, (target_ulong)0x7f7f7f7f7f7f7f7fULL);

    /* Set msb in each byte if the byte was non-zero. */
    tcg_gen_and_tl(s, tmp, source1, low7);
    tcg_gen_add_tl(s, tmp, tmp, low7);
    tcg_gen_or_tl(s, tmp, tmp, source1);

    /* Extract the msb to the lsb in each byte */
    tcg_gen_andc_tl(s, tmp, tmp, low7);
    tcg_gen_shri_tl(s, tmp, tmp, 7);

    /* Replicate the lsb of each byte across the byte. */
    tcg_gen_muli_tl(s, ret, tmp, 0xff);

    tcg_temp_free(s, tmp);
    tcg_temp_free(s, low7);
}

static bool trans_orc_b(DisasContext *ctx, arg_orc_b *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, gen_orc_b);
}

#ifdef TARGET_RISCV32
static bool trans_rev8_32(DisasContext *ctx, arg_rev8_32 *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_bswap32_tl);
}

static bool trans_zext_h_32(DisasContext *ctx, arg_zext_h_32 *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_ext16u_tl);
}
#else
static bool trans_rev8_64(DisasContext *ctx, arg_rev8_64 *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_bswap64_tl);
}

static bool trans_zext_h_64(DisasContext *ctx, arg_zext_h_64 *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, tcg_gen_ext16u_tl);
}

static void gen_clzw(TCGContext *s, TCGv ret, TCGv arg1)
{
    TCGv t = tcg_temp_new(s);
    tcg_gen_shli_tl(s, t, arg1, 32);
    tcg_gen_clzi_tl(s, ret, t, 32);
    tcg_temp_free(s, t);
}

static bool trans_clzw(DisasContext *ctx, arg_clzw *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, gen_clzw);
}

static void gen_ctzw(TCGContext *s, TCGv ret, TCGv arg1)
{
    tcg_gen_ori_tl(s, ret, arg1, (target_ulong)0xffffffff00000000ULL);
    tcg_gen_ctzi_tl(s, ret, ret, 64);
}

static bool trans_ctzw(DisasContext *ctx, arg_ctzw *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, gen_ctzw);
}

static void gen_cpopw(TCGContext *s, TCGv ret, TCGv arg1)
{
    tcg_gen_ext32u_tl(s, ret, arg1);
    tcg_gen_ctpop_tl(s, ret, ret);
}

static bool trans_cpopw(DisasContext *ctx, arg_cpopw *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary(ctx, a, gen_cpopw);
}

/* The word rotates take the count modulo 32 and sign-extend the word. */
static bool gen_rotw(DisasContext *ctx, arg_r *a, bool right)
{
    TCGContext *tcg_ctx = ctx->uc->tcg_ctx;
    TCGv src1 = tcg_temp_new(tcg_ctx), src2 = tcg_temp_new(tcg_ctx);
    TCGv_i32 t1 = tcg_temp_new_i32(tcg_ctx), t2 = tcg_temp_new_i32(tcg_ctx);

    gen_get_gpr(tcg_ctx, src1, a->rs1);
    gen_get_gpr(tcg_ctx, src2, a->rs2);
    tcg_gen_trunc_tl_i32(tcg_ctx, t1, src1);
    tcg_gen_trunc_tl_i32(tcg_ctx, t2, src2);
    tcg_gen_andi_i32(tcg_ctx, t2, t2, 31);
    if (right) {
        tcg_gen_rotr_i32(tcg_ctx, t1, t1, t2);
    } else {
        tcg_gen_rotl_i32(tcg_ctx, t1, t1, t2);
    }
    tcg_gen_ext_i32_tl(tcg_ctx, src1, t1);
    gen_set_gpr(tcg_ctx, a->rd, src1);
    tcg_temp_free_i32(tcg_ctx, t1);
    tcg_temp_free_i32(tcg_ctx, t2);
    tcg_temp_free(tcg_ctx, src1);
    tcg_temp_free(tcg_ctx, src2);
    return true;
}

static bool trans_rolw(DisasContext *ctx, arg_rolw *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_rotw(ctx, a, false);
}

static bool trans_rorw(DisasContext *ctx, arg_rorw *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_rotw(ctx, a, true);
}

static void gen_roriw(TCGContext *s, TCGv ret, TCGv arg1, int shamt)
{
    TCGv_i32 t = tcg_temp_new_i32(s);
    tcg_gen_trunc_tl_i32(s, t, arg1);
    tcg_gen_rotri_i32(s, t, t, shamt);
    tcg_gen_ext_i32_tl(s, ret, t);
    tcg_temp_free_i32(s, t);
}

static bool trans_roriw(DisasContext *ctx, arg_roriw *a)
{
    REQUIRE_ZB(ctx, ext_zbb);
    return gen_unary_imm(ctx, a, gen_roriw);
}
#endif

/* Zbc */

static void gen_clmulh(TCGContext *s, TCGv ret, TCGv arg1, TCGv arg2)
{
    gen_helper_clmulr(s, ret, arg1, arg2);
    tcg_gen_shri_tl(s, ret, ret, 1);
}

static bool trans_clmul(DisasContext *ctx, arg_clmul *a)
{
    REQUIRE_ZB(ctx, ext_zbc);
    return gen_arith(ctx->uc->tcg_ctx, a, gen_helper_clmul);
}

static bool trans_clmulh(DisasContext *ctx, arg_clmulh *a)
{
    REQUIRE_ZB(ctx, ext_zbc);
    return gen_arith(ctx->uc->tcg_ctx, a, gen_clmulh);
}

static bool trans_clmulr(DisasContext *ctx, arg_clmulr *a)
{
    REQUIRE_ZB(ctx, ext_zbc);
    return gen_arith(ctx->uc->tcg_ctx, a, gen_helper_clmulr);
}

/* Zbs */

/* 1 << (amount mod XLEN) */
static void gen_bit_mask(TCGContext *s, TCGv ret, TCGv amount)
{
    TCGv one = tcg_const_tl(s, 1);
    tcg_gen_andi_tl(s, ret, amount, TARGET_LONG_BITS - 1);
    tcg_gen_shl_tl(s, ret, one, ret);
    tcg_temp_free(s, one);
}

static void gen_bset(TCGContext *s, TCGv ret, TCGv arg1, TCGv arg2)
{
    TCGv m = tcg_temp_new(s);
    gen_bit_mask(s, m, arg2);
    tcg_gen_or_tl(s, ret, arg1, m);
    tcg_temp_free(s, m);
}

static void gen_bclr(TCGContext *s, TCGv ret, TCGv arg1, TCGv arg2)
{
    TCGv m = tcg_temp_new(s);
    gen_bit_mask(s, m, arg2);
    tcg_gen_andc_tl(s, ret, arg1, m);
    tcg_temp_free(s, m);
}

static void gen_binv(TCGContext *s, TCGv ret, TCGv arg1, TCGv arg2)
{
    TCGv m = tcg_temp_new(s);
    gen_bit_mask(s, m, arg2);
    tcg_gen_xor_tl(s, ret, arg1, m);
    tcg_temp_free(s, m);
}

static void gen_bext(TCGContext *s, TCGv ret, TCGv arg1, TCGv arg2)
{
    TCGv t = tcg_temp_new(s);
    tcg_gen_andi_tl(s, t, arg2, TARGET_LONG_BITS - 1);
    tcg_gen_shr_tl(s, ret, arg1, t);
    tcg_gen_andi_tl(s, ret, ret, 1);
    tcg_temp_free(s, t);
}

static bool trans_bset(DisasContext *ctx, arg_bset *a)
{
    REQUIRE_ZB(ctx, ext_zbs);
    return gen_arith(ctx->uc->tcg_ctx, a, gen_bset);
}

static bool trans_bclr(DisasContext *ctx, arg_bclr *a)
{
    REQUIRE_ZB(ctx, ext_zbs);
    return gen_arith(ctx->uc->tcg_ctx, a, gen_bclr);
}

static bool trans_binv(DisasContext *ctx, arg_binv *a)
{
    REQUIRE_ZB(ctx, ext_zbs);
    return gen_arith(ctx->uc->tcg_ctx, a, gen_binv);
}

static bool trans_bext(DisasContext *ctx, arg_bext *a)
{
    REQUIRE_ZB(ctx, ext_zbs);
    return gen_arith(ctx->uc->tcg_ctx, a, gen_bext);
}

static void gen_bseti(TCGContext *s, TCGv ret, TCGv arg1, int shamt)
{
    tcg_gen_ori_tl(s, ret, arg1, (target_ulong)1 << shamt);
}

static void gen_bclri(TCGContext *s, TCGv ret, TCGv arg1, int shamt)
{
    tcg_gen_andi_tl(s, ret, arg1, ~((target_ulong)1 << shamt));
}

static void gen_binvi(TCGContext *s, TCGv ret, TCGv arg1, int shamt)
{
    tcg_gen_xori_tl(s, ret, arg1, (target_ulong)1 << shamt);
}

static void gen_bexti(TCGContext *s, TCGv ret, TCGv arg1, int shamt)
{
    tcg_gen_extract_tl(s, ret, arg1, shamt, 1);
}

static bool trans_bseti(DisasContext *ctx, arg_bseti *a)
{
    REQUIRE_ZB(ctx, ext_zbs);
    return gen_unary_imm(ctx, a, gen_bseti);
}

static bool trans_bclri(DisasContext *ctx, arg_bclri *a)
{
    REQUIRE_ZB(ctx, ext_zbs);
    return gen_unary_imm(ctx, a, gen_bclri);
}

static bool trans_binvi(DisasContext *ctx, arg_binvi *a)
{
    REQUIRE_ZB(ctx, ext_zbs);
    return gen_unary_imm(ctx, a, gen_binvi);
}

static bool trans_bexti(DisasContext *ctx, arg_bexti *a)
{
    REQUIRE_ZB(ctx, ext_zbs);
    return gen_unary_imm(ctx, a, gen_bexti);
}
