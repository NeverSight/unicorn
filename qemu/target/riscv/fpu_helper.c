/*
 * RISC-V FPU Emulation Helpers for QEMU.
 *
 * Copyright (c) 2016-2017 Sagar Karandikar, sagark@eecs.berkeley.edu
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

/* Modified by NeverD contributors, 2026-12-23: FMIN and FMAX follow IEEE
   754-2019 minimumNumber and maximumNumber from version 2.2 of the F
   extension; the Zfa and Zfhmin helpers. */

#include "qemu/osdep.h"
#include "cpu.h"
#include "qemu/host-utils.h"
#include "exec/exec-all.h"
#include "exec/helper-proto.h"
#include "fpu/softfloat.h"

#define RISCV_NANBOX32_MASK UINT64_C(0xffffffff00000000)

static uint64_t nanbox_s(float32 f)
{
    return (uint64_t)f | RISCV_NANBOX32_MASK;
}

static float32 check_nanbox_s(uint64_t f)
{
    if ((f & RISCV_NANBOX32_MASK) == RISCV_NANBOX32_MASK) {
        return (uint32_t)f;
    }

    return 0x7fc00000u;
}

#define RISCV_NANBOX16_MASK UINT64_C(0xffffffffffff0000)

static uint64_t nanbox_h(float16 f)
{
    return (uint64_t)f | RISCV_NANBOX16_MASK;
}

/* A half-precision value that is not NaN-boxed reads as the canonical NaN. */
static float16 check_nanbox_h(uint64_t f)
{
    if ((f & RISCV_NANBOX16_MASK) == RISCV_NANBOX16_MASK) {
        return (uint16_t)f;
    }

    return 0x7e00u;
}

target_ulong riscv_cpu_get_fflags(CPURISCVState *env)
{
    int soft = get_float_exception_flags(&env->fp_status);
    target_ulong hard = 0;

    hard |= (soft & float_flag_inexact) ? FPEXC_NX : 0;
    hard |= (soft & float_flag_underflow) ? FPEXC_UF : 0;
    hard |= (soft & float_flag_overflow) ? FPEXC_OF : 0;
    hard |= (soft & float_flag_divbyzero) ? FPEXC_DZ : 0;
    hard |= (soft & float_flag_invalid) ? FPEXC_NV : 0;

    return hard;
}

void riscv_cpu_set_fflags(CPURISCVState *env, target_ulong hard)
{
    int soft = 0;

    soft |= (hard & FPEXC_NX) ? float_flag_inexact : 0;
    soft |= (hard & FPEXC_UF) ? float_flag_underflow : 0;
    soft |= (hard & FPEXC_OF) ? float_flag_overflow : 0;
    soft |= (hard & FPEXC_DZ) ? float_flag_divbyzero : 0;
    soft |= (hard & FPEXC_NV) ? float_flag_invalid : 0;

    set_float_exception_flags(soft, &env->fp_status);
}

void helper_set_rounding_mode(CPURISCVState *env, uint32_t rm)
{
    int softrm;

    if (rm == 7) {
        rm = env->frm;
    }
    switch (rm) {
    case 0:
        softrm = float_round_nearest_even;
        break;
    case 1:
        softrm = float_round_to_zero;
        break;
    case 2:
        softrm = float_round_down;
        break;
    case 3:
        softrm = float_round_up;
        break;
    case 4:
        softrm = float_round_ties_away;
        break;
    default:
        riscv_raise_exception(env, RISCV_EXCP_ILLEGAL_INST, GETPC());
    }

    set_float_rounding_mode(softrm, &env->fp_status);
}

uint64_t helper_fmadd_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2,
                        uint64_t frs3)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);
    frs3 = check_nanbox_s(frs3);

    return nanbox_s(float32_muladd(frs1, frs2, frs3, 0, &env->fp_status));
}

uint64_t helper_fmadd_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2,
                        uint64_t frs3)
{
    return float64_muladd(frs1, frs2, frs3, 0, &env->fp_status);
}

uint64_t helper_fmsub_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2,
                        uint64_t frs3)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);
    frs3 = check_nanbox_s(frs3);

    return nanbox_s(float32_muladd(frs1, frs2, frs3,
                                   float_muladd_negate_c, &env->fp_status));
}

uint64_t helper_fmsub_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2,
                        uint64_t frs3)
{
    return float64_muladd(frs1, frs2, frs3, float_muladd_negate_c,
                          &env->fp_status);
}

uint64_t helper_fnmsub_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2,
                         uint64_t frs3)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);
    frs3 = check_nanbox_s(frs3);

    return nanbox_s(float32_muladd(frs1, frs2, frs3,
                                   float_muladd_negate_product,
                                   &env->fp_status));
}

uint64_t helper_fnmsub_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2,
                         uint64_t frs3)
{
    return float64_muladd(frs1, frs2, frs3, float_muladd_negate_product,
                          &env->fp_status);
}

uint64_t helper_fnmadd_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2,
                         uint64_t frs3)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);
    frs3 = check_nanbox_s(frs3);

    return nanbox_s(float32_muladd(frs1, frs2, frs3,
                                   float_muladd_negate_c |
                                   float_muladd_negate_product,
                                   &env->fp_status));
}

uint64_t helper_fnmadd_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2,
                         uint64_t frs3)
{
    return float64_muladd(frs1, frs2, frs3, float_muladd_negate_c |
                          float_muladd_negate_product, &env->fp_status);
}

uint64_t helper_fadd_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);

    return nanbox_s(float32_add(frs1, frs2, &env->fp_status));
}

uint64_t helper_fsub_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);

    return nanbox_s(float32_sub(frs1, frs2, &env->fp_status));
}

uint64_t helper_fmul_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);

    return nanbox_s(float32_mul(frs1, frs2, &env->fp_status));
}

uint64_t helper_fdiv_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);

    return nanbox_s(float32_div(frs1, frs2, &env->fp_status));
}

/*
 * From version 2.2 of the F extension, which this port ties to privileged
 * version 1.11 as upstream QEMU does, FMIN and FMAX are IEEE 754-2019
 * minimumNumber and maximumNumber: they return the number when the other
 * operand is any NaN, a signaling one included, which raises invalid.
 * IEEE 754-2008 minNum and maxNum, before that, give NaN for a signaling
 * NaN. With a signaling operand quieted, minNum and maxNum select alike.
 */
static float32 fminmax_s(CPURISCVState *env, float32 a, float32 b, bool max)
{
    float_status *s = &env->fp_status;

    if (env->priv_ver >= PRIV_VERSION_1_11_0 &&
        (float32_is_signaling_nan(a, s) || float32_is_signaling_nan(b, s))) {
        float_raise(float_flag_invalid, s);
        if (float32_is_signaling_nan(a, s)) {
            a = float32_silence_nan(a, s);
        }
        if (float32_is_signaling_nan(b, s)) {
            b = float32_silence_nan(b, s);
        }
    }
    return max ? float32_maxnum(a, b, s) : float32_minnum(a, b, s);
}

static float64 fminmax_d(CPURISCVState *env, float64 a, float64 b, bool max)
{
    float_status *s = &env->fp_status;

    if (env->priv_ver >= PRIV_VERSION_1_11_0 &&
        (float64_is_signaling_nan(a, s) || float64_is_signaling_nan(b, s))) {
        float_raise(float_flag_invalid, s);
        if (float64_is_signaling_nan(a, s)) {
            a = float64_silence_nan(a, s);
        }
        if (float64_is_signaling_nan(b, s)) {
            b = float64_silence_nan(b, s);
        }
    }
    return max ? float64_maxnum(a, b, s) : float64_minnum(a, b, s);
}

uint64_t helper_fmin_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return nanbox_s(fminmax_s(env, check_nanbox_s(frs1), check_nanbox_s(frs2),
                              false));
}

uint64_t helper_fmax_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return nanbox_s(fminmax_s(env, check_nanbox_s(frs1), check_nanbox_s(frs2),
                              true));
}

uint64_t helper_fsqrt_s(CPURISCVState *env, uint64_t frs1)
{
    frs1 = check_nanbox_s(frs1);

    return nanbox_s(float32_sqrt(frs1, &env->fp_status));
}

target_ulong helper_fle_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);

    return float32_le(frs1, frs2, &env->fp_status);
}

target_ulong helper_flt_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);

    return float32_lt(frs1, frs2, &env->fp_status);
}

target_ulong helper_feq_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    frs1 = check_nanbox_s(frs1);
    frs2 = check_nanbox_s(frs2);

    return float32_eq_quiet(frs1, frs2, &env->fp_status);
}

target_ulong helper_fcvt_w_s(CPURISCVState *env, uint64_t frs1)
{
    frs1 = check_nanbox_s(frs1);

    return float32_to_int32(frs1, &env->fp_status);
}

target_ulong helper_fcvt_wu_s(CPURISCVState *env, uint64_t frs1)
{
    frs1 = check_nanbox_s(frs1);

    return (int32_t)float32_to_uint32(frs1, &env->fp_status);
}

#if defined(TARGET_RISCV64)
uint64_t helper_fcvt_l_s(CPURISCVState *env, uint64_t frs1)
{
    frs1 = check_nanbox_s(frs1);

    return float32_to_int64(frs1, &env->fp_status);
}

uint64_t helper_fcvt_lu_s(CPURISCVState *env, uint64_t frs1)
{
    frs1 = check_nanbox_s(frs1);

    return float32_to_uint64(frs1, &env->fp_status);
}
#endif

uint64_t helper_fcvt_s_w(CPURISCVState *env, target_ulong rs1)
{
    return nanbox_s(int32_to_float32((int32_t)rs1, &env->fp_status));
}

uint64_t helper_fcvt_s_wu(CPURISCVState *env, target_ulong rs1)
{
    return nanbox_s(uint32_to_float32((uint32_t)rs1, &env->fp_status));
}

#if defined(TARGET_RISCV64)
uint64_t helper_fcvt_s_l(CPURISCVState *env, uint64_t rs1)
{
    return nanbox_s(int64_to_float32(rs1, &env->fp_status));
}

uint64_t helper_fcvt_s_lu(CPURISCVState *env, uint64_t rs1)
{
    return nanbox_s(uint64_to_float32(rs1, &env->fp_status));
}
#endif

target_ulong helper_fclass_s(uint64_t frs1)
{
    float32 f = check_nanbox_s(frs1);
    bool sign = float32_is_neg(f);

    if (float32_is_infinity(f)) {
        return sign ? 1 << 0 : 1 << 7;
    } else if (float32_is_zero(f)) {
        return sign ? 1 << 3 : 1 << 4;
    } else if (float32_is_zero_or_denormal(f)) {
        return sign ? 1 << 2 : 1 << 5;
    } else if (float32_is_any_nan(f)) {
        float_status s = { 0 }; /* for snan_bit_is_one */
        return float32_is_quiet_nan(f, &s) ? 1 << 9 : 1 << 8;
    } else {
        return sign ? 1 << 1 : 1 << 6;
    }
}

uint64_t helper_fadd_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_add(frs1, frs2, &env->fp_status);
}

uint64_t helper_fsub_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_sub(frs1, frs2, &env->fp_status);
}

uint64_t helper_fmul_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_mul(frs1, frs2, &env->fp_status);
}

uint64_t helper_fdiv_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_div(frs1, frs2, &env->fp_status);
}

uint64_t helper_fmin_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return fminmax_d(env, frs1, frs2, false);
}

uint64_t helper_fmax_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return fminmax_d(env, frs1, frs2, true);
}

uint64_t helper_fcvt_s_d(CPURISCVState *env, uint64_t rs1)
{
    return nanbox_s(float64_to_float32(rs1, &env->fp_status));
}

uint64_t helper_fcvt_d_s(CPURISCVState *env, uint64_t rs1)
{
    rs1 = check_nanbox_s(rs1);

    return float32_to_float64(rs1, &env->fp_status);
}

uint64_t helper_fsqrt_d(CPURISCVState *env, uint64_t frs1)
{
    return float64_sqrt(frs1, &env->fp_status);
}

target_ulong helper_fle_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_le(frs1, frs2, &env->fp_status);
}

target_ulong helper_flt_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_lt(frs1, frs2, &env->fp_status);
}

target_ulong helper_feq_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_eq_quiet(frs1, frs2, &env->fp_status);
}

target_ulong helper_fcvt_w_d(CPURISCVState *env, uint64_t frs1)
{
    return float64_to_int32(frs1, &env->fp_status);
}

target_ulong helper_fcvt_wu_d(CPURISCVState *env, uint64_t frs1)
{
    return (int32_t)float64_to_uint32(frs1, &env->fp_status);
}

#if defined(TARGET_RISCV64)
uint64_t helper_fcvt_l_d(CPURISCVState *env, uint64_t frs1)
{
    return float64_to_int64(frs1, &env->fp_status);
}

uint64_t helper_fcvt_lu_d(CPURISCVState *env, uint64_t frs1)
{
    return float64_to_uint64(frs1, &env->fp_status);
}
#endif

uint64_t helper_fcvt_d_w(CPURISCVState *env, target_ulong rs1)
{
    return int32_to_float64((int32_t)rs1, &env->fp_status);
}

uint64_t helper_fcvt_d_wu(CPURISCVState *env, target_ulong rs1)
{
    return uint32_to_float64((uint32_t)rs1, &env->fp_status);
}

#if defined(TARGET_RISCV64)
uint64_t helper_fcvt_d_l(CPURISCVState *env, uint64_t rs1)
{
    return int64_to_float64(rs1, &env->fp_status);
}

uint64_t helper_fcvt_d_lu(CPURISCVState *env, uint64_t rs1)
{
    return uint64_to_float64(rs1, &env->fp_status);
}
#endif

target_ulong helper_fclass_d(uint64_t frs1)
{
    float64 f = frs1;
    bool sign = float64_is_neg(f);

    if (float64_is_infinity(f)) {
        return sign ? 1 << 0 : 1 << 7;
    } else if (float64_is_zero(f)) {
        return sign ? 1 << 3 : 1 << 4;
    } else if (float64_is_zero_or_denormal(f)) {
        return sign ? 1 << 2 : 1 << 5;
    } else if (float64_is_any_nan(f)) {
        float_status s = { 0 }; /* for snan_bit_is_one */
        return float64_is_quiet_nan(f, &s) ? 1 << 9 : 1 << 8;
    } else {
        return sign ? 1 << 1 : 1 << 6;
    }
}

/* Zfa: IEEE 754-2019 minimum and maximum, which give the canonical NaN for
   a NaN operand and order -0 below +0. */
uint64_t helper_fminm_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return nanbox_s(float32_min(check_nanbox_s(frs1), check_nanbox_s(frs2),
                                &env->fp_status));
}

uint64_t helper_fmaxm_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return nanbox_s(float32_max(check_nanbox_s(frs1), check_nanbox_s(frs2),
                                &env->fp_status));
}

uint64_t helper_fminm_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_min(frs1, frs2, &env->fp_status);
}

uint64_t helper_fmaxm_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_max(frs1, frs2, &env->fp_status);
}

/* FROUND rounds to an integer in the same format without raising inexact;
   FROUNDNX raises it. */
uint64_t helper_fround_s(CPURISCVState *env, uint64_t frs1)
{
    float_status *fs = &env->fp_status;
    const int inexact = get_float_exception_flags(fs) & float_flag_inexact;
    float32 r = float32_round_to_int(check_nanbox_s(frs1), fs);

    set_float_exception_flags((get_float_exception_flags(fs) &
                               ~float_flag_inexact) | inexact, fs);
    return nanbox_s(r);
}

uint64_t helper_froundnx_s(CPURISCVState *env, uint64_t frs1)
{
    return nanbox_s(float32_round_to_int(check_nanbox_s(frs1),
                                         &env->fp_status));
}

uint64_t helper_fround_d(CPURISCVState *env, uint64_t frs1)
{
    float_status *fs = &env->fp_status;
    const int inexact = get_float_exception_flags(fs) & float_flag_inexact;
    float64 r = float64_round_to_int(frs1, fs);

    set_float_exception_flags((get_float_exception_flags(fs) &
                               ~float_flag_inexact) | inexact, fs);
    return r;
}

uint64_t helper_froundnx_d(CPURISCVState *env, uint64_t frs1)
{
    return float64_round_to_int(frs1, &env->fp_status);
}

/*
 * FCVTMOD.W.D: the double rounded toward zero, modulo 2^32, sign-extended.
 * A NaN or an infinity gives 0. Those and integers outside the 32-bit
 * range raise invalid alone; otherwise a dropped fraction raises inexact.
 */
uint64_t helper_fcvtmod_w_d(CPURISCVState *env, uint64_t value)
{
    const bool sign = value >> 63;
    const int exp = (value >> 52) & 0x7ff;
    const uint64_t frac = value & ((UINT64_C(1) << 52) - 1);
    const uint64_t m = frac | (UINT64_C(1) << 52);
    bool overflow;
    uint64_t r;
    int e;

    if (exp == 0x7ff) {
        float_raise(float_flag_invalid, &env->fp_status);
        return 0;
    }
    if (exp == 0 && frac == 0) {
        return 0;
    }
    e = exp - 1023;
    if (e < 0) {
        float_raise(float_flag_inexact, &env->fp_status);
        return 0;
    }
    if (e <= 52) {
        const int sh = 52 - e;

        r = m >> sh;
        /* only -2^31 is in range with this exponent */
        overflow = e > 31 || (e == 31 && !(sign && r == (UINT64_C(1) << 31)));
        if (!overflow && (m & ((UINT64_C(1) << sh) - 1))) {
            float_raise(float_flag_inexact, &env->fp_status);
        }
    } else {
        const int sh = e - 52;

        r = sh < 64 ? m << sh : 0;
        overflow = true;
    }
    if (overflow) {
        float_raise(float_flag_invalid, &env->fp_status);
    }
    if (sign) {
        r = -r;
    }
    return (uint64_t)(int64_t)(int32_t)(uint32_t)r;
}

/* FLEQ and FLTQ compare quietly: only a signaling NaN raises invalid. */
target_ulong helper_fleq_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float32_le_quiet(check_nanbox_s(frs1), check_nanbox_s(frs2),
                            &env->fp_status);
}

target_ulong helper_fltq_s(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float32_lt_quiet(check_nanbox_s(frs1), check_nanbox_s(frs2),
                            &env->fp_status);
}

target_ulong helper_fleq_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_le_quiet(frs1, frs2, &env->fp_status);
}

target_ulong helper_fltq_d(CPURISCVState *env, uint64_t frs1, uint64_t frs2)
{
    return float64_lt_quiet(frs1, frs2, &env->fp_status);
}

/* Zfhmin conversions */
uint64_t helper_fcvt_s_h(CPURISCVState *env, uint64_t rs1)
{
    return nanbox_s(float16_to_float32(check_nanbox_h(rs1), true,
                                       &env->fp_status));
}

uint64_t helper_fcvt_h_s(CPURISCVState *env, uint64_t rs1)
{
    return nanbox_h(float32_to_float16(check_nanbox_s(rs1), true,
                                       &env->fp_status));
}

uint64_t helper_fcvt_d_h(CPURISCVState *env, uint64_t rs1)
{
    return float16_to_float64(check_nanbox_h(rs1), true, &env->fp_status);
}

uint64_t helper_fcvt_h_d(CPURISCVState *env, uint64_t rs1)
{
    return nanbox_h(float64_to_float16(rs1, true, &env->fp_status));
}
