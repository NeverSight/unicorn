/*
 * RISC-V translation routines for the Zicond, Zimop, Zcmop, Zicbom, Zicboz
 * and Zcb extensions, from upstream QEMU's trans_rvzicond.c.inc,
 * trans_rvzimop.c.inc, trans_rvzcmop.c.inc, trans_rvzicbo.c.inc and
 * trans_rvzce.c.inc.
 *
 * Adapted by NeverD contributors, 2026-12-23: this port's TCG interfaces;
 * CBO.ZERO stores through the ordinary memory path, so that memory hooks
 * and unmapped memory behave as for any store, and the cache-block
 * management instructions check no access, as cache maintenance by address
 * does on this port's other targets.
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
