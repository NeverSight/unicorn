/*
 * SSE and AVX instructions that the host executes
 *
 * Copyright (c) 2026 NeverD contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */
/* Modified by NeverD contributors, 2026-12-28: VCVTPS2PH; MXCSR behind a
   VCVTPS2PH whose store faults. */

/*
 * An x86-64 host with AVX has the instructions of the guest. Translated code
 * loads their operands from the CPU state, executes them and stores the
 * result (tcg_gen_x86_sse). The functions below return false for what the
 * host does not execute: that is left to its helper.
 *
 * Registers are read and written by 128 bits, so that a load finds its data
 * in the one store that wrote them; a YMM register is two of these halves.
 */

/* How the fused multiply-addition with the opcode B behind 0F 38 takes its
 * signs, for its helper: bit 0 negates the addend and bit 1 the product, 4
 * alternates subtraction and addition, 5 addition and subtraction. */
static int x86_fma_variant(int b)
{
    const int low = b & 0xf;

    return low < 8 ? low - 2 : (low - 8) >> 1;
}

#ifdef TCG_TARGET_SSE_SLOW_PATH

/* The conversions of integers, as the others are. */
static void sse_model_cvtsi2ss(CPUX86State *env, ZMMReg *d, ZMMReg *s)
{
    helper_cvtsi2ss(env, d, s->ZMM_L(0));
}

static void sse_model_cvtsi2sd(CPUX86State *env, ZMMReg *d, ZMMReg *s)
{
    helper_cvtsi2sd(env, d, s->ZMM_L(0));
}

static void sse_model_cvtsq2ss(CPUX86State *env, ZMMReg *d, ZMMReg *s)
{
    helper_cvtsq2ss(env, d, s->ZMM_Q(0));
}

static void sse_model_cvtsq2sd(CPUX86State *env, ZMMReg *d, ZMMReg *s)
{
    helper_cvtsq2sd(env, d, s->ZMM_Q(0));
}

/* The fused multiply-additions: OP is the opcode, and the destination is a
 * source as well. */
static void sse_model_fma(CPUX86State *env, ZMMReg *d, ZMMReg *s, uint32_t op,
                          void (*fma)(CPUX86State *, ZMMReg *, ZMMReg *,
                                      ZMMReg *, ZMMReg *, int))
{
    const int variant = x86_fma_variant(op);
    ZMMReg result;

    memcpy(&result, &d[1], 16);
    switch (op & 0xf0) {
    case 0x90: /* 132 */
        fma(env, &result, &d[1], s, &d[0], variant);
        break;
    case 0xa0: /* 213 */
        fma(env, &result, &d[0], &d[1], s, variant);
        break;
    default: /* 231 */
        fma(env, &result, &d[0], s, &d[1], variant);
        break;
    }
    memcpy(&d[0], &result, 16);
}

static void sse_model_fmaps(CPUX86State *env, ZMMReg *d, ZMMReg *s, uint32_t op)
{
    sse_model_fma(env, d, s, op, helper_fma_ps);
}

static void sse_model_fmapd(CPUX86State *env, ZMMReg *d, ZMMReg *s, uint32_t op)
{
    sse_model_fma(env, d, s, op, helper_fma_pd);
}

static void sse_model_fmass(CPUX86State *env, ZMMReg *d, ZMMReg *s, uint32_t op)
{
    sse_model_fma(env, d, s, op, helper_fma_ss);
}

static void sse_model_fmasd(CPUX86State *env, ZMMReg *d, ZMMReg *s, uint32_t op)
{
    sse_model_fma(env, d, s, op, helper_fma_sd);
}

/* Of VCVTPS2PH to memory, see gen_sse_host_halves: says that there are news,
 * and leaves MXCSR alone. */
static void sse_model_halves(CPUX86State *env, ZMMReg *d, ZMMReg *s,
                             uint32_t imm)
{
    d->ZMM_Q(1) = 1;
}

/* Whether the host may do floating-point arithmetic for this block: MXCSR
 * masks every exception, rounds to nearest and has denormals. */
static bool sse_host_floats(DisasContext *s)
{
    return TCG_TARGET_HAS_x86_sse &&
           !(s->flags & (HF_SIMD_EXC_MASK | HF_MXCSR_MASK));
}

/*
 * How the host executes the instruction with the opcode B behind 0F and the
 * prefix B1 on XMM registers: completes INSN (X86_SSE_*), and gives in MODEL
 * the helper of one that may raise an exception.
 */
static bool sse_host_0f(int b, int b1, unsigned *insn, const void **model)
{
#define SSE_MODELS(op)                                                         \
    {                                                                          \
        helper_##op##ps, helper_##op##pd, helper_##op##ss, helper_##op##sd     \
    }
    static X86SSEModel *const arithmetic[][4] = {
        [0x1] = SSE_MODELS(sqrt),
        [0x8] = SSE_MODELS(add),
        [0x9] = SSE_MODELS(mul),
        [0xa] = {helper_cvtps2pd, helper_cvtpd2ps, helper_cvtss2sd,
                 helper_cvtsd2ss},
        [0xb] = {helper_cvtdq2ps, helper_cvtps2dq, helper_cvttps2dq, NULL},
        [0xc] = SSE_MODELS(sub),
        [0xd] = SSE_MODELS(min),
        [0xe] = SSE_MODELS(div),
        [0xf] = SSE_MODELS(max),
    };
#undef SSE_MODELS
    static X86SSEModelImm *const compares[] = {
        helper_cmpps_predicate, helper_cmppd_predicate, helper_cmpss_predicate,
        helper_cmpsd_predicate};

    switch (b) {
    case 0x51: /* sqrt */
    case 0x5a: /* conversions between the formats */
        /* The scalar forms keep the rest of the first source. */
        *insn |= b1 >= 2 ? X86_SSE_SRC1_ALL : X86_SSE_SRC1_NONE;
        *model = arithmetic[b & 0xf][b1];
        return true;
    case 0x5b: /* cvtdq2ps, cvtps2dq, cvttps2dq */
        *model = arithmetic[b & 0xf][b1];
        return *model;
    case 0x58: /* add */
    case 0x59: /* mul */
    case 0x5c: /* sub */
    case 0x5d: /* min */
    case 0x5e: /* div */
    case 0x5f: /* max */
        *insn |= X86_SSE_SRC1_ALL;
        *model = arithmetic[b & 0xf][b1];
        return true;
    case 0xc2: /* cmp */
        *insn |= X86_SSE_SRC1_ALL | X86_SSE_IMM;
        *model = compares[b1];
        return true;
    case 0xe6: /* cvttpd2dq, cvtdq2pd, cvtpd2dq */
        if (b1 == 2) {
            *insn |= X86_SSE_QUIET;
        } else {
            *model = b1 == 1 ? helper_cvttpd2dq : helper_cvtpd2dq;
        }
        return b1 != 0;
    case 0x7c: /* hadd */
        *insn |= X86_SSE_SRC1_ALL;
        *model = b1 == 1 ? helper_haddpd : helper_haddps;
        return b1 & 1;
    case 0x7d: /* hsub */
        *insn |= X86_SSE_SRC1_ALL;
        *model = b1 == 1 ? helper_hsubpd : helper_hsubps;
        return b1 & 1;
    case 0xd0: /* addsub */
        *insn |= X86_SSE_SRC1_ALL;
        *model = b1 == 1 ? helper_addsubpd : helper_addsubps;
        return b1 & 1;
    case 0x14: /* unpckl */
    case 0x15: /* unpckh */
    case 0x54: /* and */
    case 0x55: /* andn */
    case 0x56: /* or */
    case 0x57: /* xor */
        *insn |= X86_SSE_QUIET | X86_SSE_SRC1_ALL;
        return b1 <= 1;
    case 0xc6: /* shuf */
        *insn |= X86_SSE_QUIET | X86_SSE_SRC1_ALL | X86_SSE_IMM;
        return b1 <= 1;
    case 0x70: /* pshufd, pshufhw, pshuflw */
        *insn |= X86_SSE_QUIET | X86_SSE_IMM;
        return b1 != 0;
    case 0xd6: /* movq */
    case 0xd7: /* pmovmskb */
    case 0xe7: /* movntdq */
    case 0xf0: /* lddqu */
    case 0xf7: /* maskmovdqu */
        return false;
    default:
        /* punpck, pack, pcmpgt and pcmpeq, and the integer arithmetic */
        *insn |= X86_SSE_QUIET | X86_SSE_SRC1_ALL;
        return b1 == 1 &&
               ((b >= 0x60 && b <= 0x6d) || (b >= 0x74 && b <= 0x76) ||
                (b >= 0xd1 && b <= 0xfe));
    }
}

/* The same for the opcodes behind 66 0F 38. */
static bool sse_host_0f38(int b, unsigned *insn, const void **model)
{
    *insn |= X86_SSE_QUIET;
    switch (b) {
    case 0x13: /* vcvtph2ps */
        *insn &= ~X86_SSE_QUIET;
        *model = helper_cvtph2ps;
        return have_f16c;
    case 0x1c: /* pabsb */
    case 0x1d: /* pabsw */
    case 0x1e: /* pabsd */
    case 0x20: /* pmovsx */
    case 0x21:
    case 0x22:
    case 0x23:
    case 0x24:
    case 0x25:
    case 0x30: /* pmovzx */
    case 0x31:
    case 0x32:
    case 0x33:
    case 0x34:
    case 0x35:
    case 0x41: /* phminposuw */
        return true;
    case 0x18: /* vbroadcastss */
    case 0x58: /* vpbroadcastd */
    case 0x59: /* vpbroadcastq */
    case 0x78: /* vpbroadcastb */
    case 0x79: /* vpbroadcastw */
        return have_avx2;
    case 0xdb: /* aesimc */
        return have_aes;
    case 0xdc: /* aesenc */
    case 0xdd: /* aesenclast */
    case 0xde: /* aesdec */
    case 0xdf: /* aesdeclast */
        *insn |= X86_SSE_SRC1_ALL;
        return have_aes;
    case 0x45: /* vpsrlv */
    case 0x46: /* vpsravd */
    case 0x47: /* vpsllv */
        *insn |= X86_SSE_SRC1_ALL;
        return have_avx2;
    case 0x28: /* pmuldq */
    case 0x29: /* pcmpeqq */
    case 0x2b: /* packusdw */
    case 0x40: /* pmulld */
        *insn |= X86_SSE_SRC1_ALL;
        return true;
    default:
        /* pshufb to pmulhrsw, vpermilps and vpermilpd; pcmpgtq, pmin and
         * pmax */
        *insn |= X86_SSE_SRC1_ALL;
        return b <= 0x0d || (b >= 0x37 && b <= 0x3f);
    }
}

/* The same for the opcodes behind 66 0F 3A. */
static bool sse_host_0f3a(int b, unsigned *insn, const void **model)
{
    *insn |= X86_SSE_IMM;
    switch (b) {
    case 0x08: /* roundps */
        *model = helper_roundps_xmm;
        return true;
    case 0x09: /* roundpd */
        *model = helper_roundpd_xmm;
        return true;
    case 0x0a: /* roundss */
        *insn |= X86_SSE_SRC1_ALL;
        *model = helper_roundss_xmm;
        return true;
    case 0x0b: /* roundsd */
        *insn |= X86_SSE_SRC1_ALL;
        *model = helper_roundsd_xmm;
        return true;
    case 0x1d: /* vcvtps2ph */
        *insn |= X86_SSE_TO_RM;
        *model = helper_cvtps2ph;
        return have_f16c;
    case 0x04: /* vpermilps */
    case 0x05: /* vpermilpd */
        *insn |= X86_SSE_QUIET;
        return true;
    case 0x02: /* vpblendd */
        *insn |= X86_SSE_QUIET | X86_SSE_SRC1_ALL;
        return have_avx2;
    case 0x0c: /* blendps */
    case 0x0d: /* blendpd */
    case 0x0e: /* pblendw */
    case 0x0f: /* palignr */
    case 0x21: /* insertps, whose source is one element */
    case 0x42: /* mpsadbw */
        *insn |= X86_SSE_QUIET | X86_SSE_SRC1_ALL;
        return true;
    case 0x44: /* pclmulqdq */
        *insn |= X86_SSE_QUIET | X86_SSE_SRC1_ALL;
        return have_pclmul;
    case 0xdf: /* aeskeygenassist */
        *insn |= X86_SSE_QUIET;
        return have_aes;
    default:
        /* Not DPPS and DPPD: processors differ in which of several NaNs they
         * give, and their helpers are the same on every host. */
        return false;
    }
}

/* Whether the result is zero for two equal sources, whatever they are. The
 * processor knows, and does not wait for them. */
static bool sse_zero_idiom(unsigned op, int b1)
{
    switch (op) {
    case 0x57: /* xorps, xorpd */
        return true;
    case 0x64: /* pcmpgt */
    case 0x65:
    case 0x66:
    case 0xef: /* pxor */
    case 0xf8: /* psub */
    case 0xf9:
    case 0xfa:
    case 0xfb:
        return b1 == 1;
    default:
        return false;
    }
}

/*
 * Lets the host execute the instruction with the opcode OP, behind
 * X86_SSE_0F38 or X86_SSE_0F3A if it is there, and the prefix B1 (0 for none,
 * 1 for 66, 2 for F3, 3 for F2). Its operands of 128 bits are at the offsets
 * DST, SRC1 and SRC2 of the CPU state, and IMM is its immediate byte.
 */
static bool gen_sse_host(DisasContext *s, unsigned op, int b1, int dst,
                         int src1, int src2, int imm)
{
    unsigned insn = op | (unsigned)b1 << X86_SSE_PREFIX_SHIFT;
    const void *model = NULL;

    if (!TCG_TARGET_HAS_x86_sse) {
        return false;
    }
    if (op & X86_SSE_0F38 ? b1 != 1 || !sse_host_0f38(op & 0xff, &insn, &model)
        : op & X86_SSE_0F3A
            ? b1 != 1 || !sse_host_0f3a(op & 0xff, &insn, &model)
            : !sse_host_0f(op & 0xff, b1, &insn, &model)) {
        return false;
    }
    if (model && !sse_host_floats(s)) {
        return false;
    }
    if (src1 == src2 && sse_zero_idiom(op, b1)) {
        gen_op_zeroo(s, dst);
        return true;
    }
    if (insn & X86_SSE_IMM) {
        insn |= (unsigned)(imm & 0xff) << X86_SSE_IMM_SHIFT;
    }
    tcg_gen_x86_sse(s->uc->tcg_ctx, insn, dst, src1, src2, model);
    return true;
}

/* VCVTPS2PH of the 128 bits at SRC for a store that may fault: behind its
 * result, the lower half of the 128 bits at DST, are zeros, or else it has
 * raised an exception that MXCSR does not hold and is still to be done. */
static bool gen_sse_host_halves(DisasContext *s, int dst, int src, int imm)
{
    if (!have_f16c || !sse_host_floats(s)) {
        return false;
    }
    tcg_gen_x86_sse(s->uc->tcg_ctx,
                    0x1d | X86_SSE_66 | X86_SSE_0F3A | X86_SSE_TO_RM |
                        X86_SSE_IMM |
                        (unsigned)(imm & 0xff) << X86_SSE_IMM_SHIFT,
                    dst, 0, src, sse_model_halves);
    return true;
}

/*
 * The same on YMM registers, each half on its own: IMM_HIGH is the immediate
 * byte for the upper one, and STEP how far its second source is from the
 * other's. That is 16, or less where the instruction extends the elements of
 * a narrower source, or 0 where both take the same. The upper half comes
 * first, so that DST can be this source.
 */
static bool gen_sse_host_ymm(DisasContext *s, unsigned op, int b1, int dst,
                             int src1, int src2, int step, int imm,
                             int imm_high)
{
    return gen_sse_host(s, op, b1, dst + YMM_HI_LANE_OFF,
                        src1 + YMM_HI_LANE_OFF, src2 + step, imm_high) &&
           gen_sse_host(s, op, b1, dst, src1, src2, imm);
}

/* VPERMPS (B 0x16) and VPERMD (0x36): the elements of the 256 bits at DATA
 * that the ones at INDEX choose. */
static bool gen_sse_host_permute(DisasContext *s, int b, int dst, int index,
                                 int data)
{
    if (!TCG_TARGET_HAS_x86_sse || !have_avx2) {
        return false;
    }
    tcg_gen_x86_sse(s->uc->tcg_ctx,
                    b | X86_SSE_66 | X86_SSE_0F38 | X86_SSE_QUIET |
                        X86_SSE_SRC1_YMM,
                    dst, index, data, NULL);
    return true;
}

/* A fused multiply-addition with the opcode B behind 66 0F 38. */
static bool gen_sse_host_fma(DisasContext *s, int b, bool is_double, int dst,
                             int src1, int src2)
{
    static X86SSEModelImm *const models[][2] = {
        {sse_model_fmaps, sse_model_fmass}, {sse_model_fmapd, sse_model_fmasd}};
    const bool scalar = (b & 0xf) >= 8 && b & 1;

    if (!have_fma || !sse_host_floats(s)) {
        return false;
    }
    tcg_gen_x86_sse(s->uc->tcg_ctx,
                    b | X86_SSE_66 | X86_SSE_0F38 |
                        (is_double ? X86_SSE_W : 0) | X86_SSE_SRC1_DST |
                        (unsigned)b << X86_SSE_IMM_SHIFT,
                    dst, src1, src2, models[is_double][scalar]);
    return true;
}

/* An instruction behind 0F that only moves bits, with the prefix B1: the
 * operand at SRC2 may be narrower than 128 bits. SRC1 is -1 for one that has
 * no first source. */
static bool gen_sse_host_move(DisasContext *s, int b, int b1, int dst, int src1,
                              int src2)
{
    unsigned insn = b | (unsigned)b1 << X86_SSE_PREFIX_SHIFT | X86_SSE_QUIET;

    if (!TCG_TARGET_HAS_x86_sse) {
        return false;
    }
    if (src1 >= 0) {
        insn |= X86_SSE_SRC1_ALL;
    }
    tcg_gen_x86_sse(s->uc->tcg_ctx, insn, dst, src1 >= 0 ? src1 : 0, src2,
                    NULL);
    return true;
}

/* A shift by the immediate IMM: opcode B, 0x71 to 0x73, and the operation in
 * GROUP. */
static bool gen_sse_host_shift(DisasContext *s, int b, int group, int dst,
                               int src, int imm)
{
    if (!TCG_TARGET_HAS_x86_sse) {
        return false;
    }
    tcg_gen_x86_sse(s->uc->tcg_ctx,
                    b | X86_SSE_66 | X86_SSE_QUIET | X86_SSE_GROUP |
                        (unsigned)group << X86_SSE_GROUP_SHIFT | X86_SSE_IMM |
                        (unsigned)(imm & 0xff) << X86_SSE_IMM_SHIFT,
                    dst, 0, src, NULL);
    return true;
}

/* VBLENDVPS (B 0x4a), VBLENDVPD (0x4b) and VPBLENDVB (0x4c): the elements of
 * SRC2 where the sign bit at MASK is set, and of SRC1 elsewhere. */
static bool gen_sse_host_blendv(DisasContext *s, int b, int dst, int src1,
                                int src2, int mask)
{
    if (!TCG_TARGET_HAS_x86_sse) {
        return false;
    }
    tcg_gen_x86_sse(s->uc->tcg_ctx,
                    b | X86_SSE_66 | X86_SSE_0F3A | X86_SSE_QUIET |
                        X86_SSE_SRC1_ALL | X86_SSE_SRC3,
                    dst, src1, src2, (const void *)(uintptr_t)mask);
    return true;
}

/* COMISS, UCOMISS (B 0x2f and 0x2e; COMISD, UCOMISD with B1), PTEST, VTESTPS
 * and VTESTPD: sets CC_SRC, for CC_OP_EFLAGS. */
static bool gen_sse_host_flags(DisasContext *s, unsigned op, int b1, int src1,
                               int src2)
{
    static X86SSEModel *const comparisons[][2] = {
        {helper_ucomiss, helper_ucomisd}, {helper_comiss, helper_comisd}};
    TCGContext *tcg_ctx = s->uc->tcg_ctx;
    const bool floats = !(op & X86_SSE_0F38);

    if (floats ? !sse_host_floats(s) : !TCG_TARGET_HAS_x86_sse) {
        return false;
    }
    tcg_gen_x86_sse_flags(tcg_ctx, s->tmp2_i32,
                          op | (unsigned)b1 << X86_SSE_PREFIX_SHIFT |
                              X86_SSE_SRC1_ALL | (floats ? 0 : X86_SSE_QUIET),
                          src1, src2, floats ? comparisons[op & 1][b1] : NULL);
    tcg_gen_extu_i32_tl(tcg_ctx, tcg_ctx->cpu_cc_src, s->tmp2_i32);
    return true;
}

/* MOVMSKPS (B 0x50), MOVMSKPD (with B1) and PMOVMSKB (0xd7) into RET. */
static bool gen_sse_host_mask(DisasContext *s, int b, int b1, TCGv_i64 ret,
                              int src)
{
    if (!TCG_TARGET_HAS_x86_sse) {
        return false;
    }
    tcg_gen_x86_sse_int(s->uc->tcg_ctx, ret,
                        b | (unsigned)b1 << X86_SSE_PREFIX_SHIFT |
                            X86_SSE_QUIET | X86_SSE_SRC2_REG,
                        src, NULL);
    return true;
}

/* CVTSI2SS and CVTSI2SD of the 32 or 64 bits in T0. */
static bool gen_sse_host_from_int(DisasContext *s, bool is_double, MemOp size,
                                  int dst, int src1)
{
    static X86SSEModel *const models[][2] = {
        {sse_model_cvtsi2ss, sse_model_cvtsq2ss},
        {sse_model_cvtsi2sd, sse_model_cvtsq2sd}};
    /* A double has room for every integer of 32 bits. */
    const bool quiet = is_double && size != MO_64;

    if (!TCG_TARGET_HAS_x86_sse || (!quiet && !sse_host_floats(s))) {
        return false;
    }
    tcg_gen_x86_sse_from(s->uc->tcg_ctx,
                         0x2a | (is_double ? X86_SSE_F2 : X86_SSE_F3) |
                             (size == MO_64 ? X86_SSE_W : 0) |
                             (quiet ? X86_SSE_QUIET : 0) | X86_SSE_SRC1_ALL,
                         dst, src1, s->T0,
                         quiet ? NULL : models[is_double][size == MO_64]);
    return true;
}

/* CVTSS2SI, CVTSD2SI (B 0x2d) and those that truncate (0x2c), of the scalar
 * at SRC, into T0. */
static bool gen_sse_host_to_int(DisasContext *s, int b, bool is_double,
                                MemOp size, int src)
{
    static X86SSEModel32 *const models32[][2] = {
        {helper_cvttss2si, helper_cvtss2si},
        {helper_cvttsd2si, helper_cvtsd2si}};
    static X86SSEModel64 *const models64[][2] = {
        {helper_cvttss2sq, helper_cvtss2sq},
        {helper_cvttsd2sq, helper_cvtsd2sq}};
    const unsigned insn = b | (is_double ? X86_SSE_F2 : X86_SSE_F3);

    if (!sse_host_floats(s)) {
        return false;
    }
    if (size == MO_64) {
        tcg_gen_x86_sse_int(s->uc->tcg_ctx, s->T0, insn | X86_SSE_W, src,
                            models64[is_double][b & 1]);
    } else {
        tcg_gen_x86_sse_int(s->uc->tcg_ctx, s->T0, insn, src,
                            models32[is_double][b & 1]);
    }
    return true;
}

/* MOVD and MOVQ of VALUE, with zeros behind it. */
static bool gen_sse_host_movd(DisasContext *s, MemOp size, int dst,
                              TCGv_i64 value)
{
    if (!TCG_TARGET_HAS_x86_sse) {
        return false;
    }
    tcg_gen_x86_sse_from(s->uc->tcg_ctx,
                         0x6e | X86_SSE_66 | X86_SSE_QUIET |
                             (size == MO_64 ? X86_SSE_W : 0),
                         dst, 0, value, NULL);
    return true;
}

/* PINSRB, PINSRW, PINSRD and PINSRQ of VALUE as the element INDEX. */
static bool gen_sse_host_pinsr(DisasContext *s, MemOp size, int index, int dst,
                               int src1, TCGv_i64 value)
{
    static const unsigned insns[] = {
        [MO_8] = 0x20 | X86_SSE_0F3A,
        [MO_16] = 0xc4,
        [MO_32] = 0x22 | X86_SSE_0F3A,
        [MO_64] = 0x22 | X86_SSE_0F3A | X86_SSE_W,
    };

    if (!TCG_TARGET_HAS_x86_sse) {
        return false;
    }
    tcg_gen_x86_sse_from(s->uc->tcg_ctx,
                         insns[size] | X86_SSE_66 | X86_SSE_QUIET |
                             X86_SSE_SRC1_ALL | X86_SSE_IMM |
                             (unsigned)index << X86_SSE_IMM_SHIFT,
                         dst, src1, value, NULL);
    return true;
}

#else

static bool gen_sse_host(DisasContext *s, unsigned op, int b1, int dst,
                         int src1, int src2, int imm)
{
    return false;
}

static bool gen_sse_host_halves(DisasContext *s, int dst, int src, int imm)
{
    return false;
}

static bool gen_sse_host_ymm(DisasContext *s, unsigned op, int b1, int dst,
                             int src1, int src2, int step, int imm,
                             int imm_high)
{
    return false;
}

static bool gen_sse_host_permute(DisasContext *s, int b, int dst, int index,
                                 int data)
{
    return false;
}

static bool gen_sse_host_fma(DisasContext *s, int b, bool is_double, int dst,
                             int src1, int src2)
{
    return false;
}

static bool gen_sse_host_move(DisasContext *s, int b, int b1, int dst, int src1,
                              int src2)
{
    return false;
}

static bool gen_sse_host_shift(DisasContext *s, int b, int group, int dst,
                               int src, int imm)
{
    return false;
}

static bool gen_sse_host_blendv(DisasContext *s, int b, int dst, int src1,
                                int src2, int mask)
{
    return false;
}

static bool gen_sse_host_flags(DisasContext *s, unsigned op, int b1, int src1,
                               int src2)
{
    return false;
}

static bool gen_sse_host_mask(DisasContext *s, int b, int b1, TCGv_i64 ret,
                              int src)
{
    return false;
}

static bool gen_sse_host_from_int(DisasContext *s, bool is_double, MemOp size,
                                  int dst, int src1)
{
    return false;
}

static bool gen_sse_host_to_int(DisasContext *s, int b, bool is_double,
                                MemOp size, int src)
{
    return false;
}

static bool gen_sse_host_movd(DisasContext *s, MemOp size, int dst,
                              TCGv_i64 value)
{
    return false;
}

static bool gen_sse_host_pinsr(DisasContext *s, MemOp size, int index, int dst,
                               int src1, TCGv_i64 value)
{
    return false;
}

#endif
