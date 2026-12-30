/*
 *  x86 FPU, MMX/3DNow!/SSE/SSE2/SSE3/SSSE3/SSE4/PNI helpers
 *
 *  Copyright (c) 2003 Fabrice Bellard
 *  Modified by NeverD contributors, 2026-12-24: the x87 images of real mode;
 *  MXCSR in FXSAVE and FXRSTOR without CR4.OSFXSR. FNSTENV, FNSAVE, FLDENV
 *  and FRSTOR address and check their image part by part, FXSAVE and
 *  FXRSTOR theirs cell by cell. FSTP of an 80-bit value writes nothing when
 *  a part of its operand faults.
 *  Modified by NeverD contributors, 2026-12-27: what is left of an SSE
 *  instruction of the host that raised an exception; MPX in use.
 *  Modified by NeverD contributors, 2026-12-28: XSETBV without CR4.OSXSAVE is
 *  an invalid opcode at every level; segments of masked, gathered and
 *  state-image operands; MXCSR behind a VCVTPS2PH whose store faults; the
 *  intercept of XSETBV.
 *  Modified by NeverD contributors, 2026-12-29: tiles that are not in use.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

#include "qemu/osdep.h"
#include <math.h>
#include "cpu.h"
#include "exec/helper-proto.h"
#include "qemu/host-utils.h"
#include "exec/exec-all.h"
#include "exec/cpu_ldst.h"
#include "fpu/softfloat.h"
#include "segmented-operand.h"
#include "x87-transcendental.h"
#include "tcg/tcg.h"
#ifdef TCG_TARGET_SSE_SLOW_PATH
#include <xmmintrin.h>
#endif

#define FPU_RC_MASK         0xc00
#define FPU_RC_NEAR         0x000
#define FPU_RC_DOWN         0x400
#define FPU_RC_UP           0x800
#define FPU_RC_CHOP         0xc00

/* the following deal with x86 long double-precision numbers */
#define MAXEXPD 0x7fff
#define EXPBIAS 16383
#define EXPD(fp)        (fp.l.upper & 0x7fff)
#define SIGND(fp)       ((fp.l.upper) & 0x8000)
#define MANTD(fp)       (fp.l.lower)
#define BIASEXPONENT(fp) fp.l.upper = (fp.l.upper & ~(0x7fff)) | EXPBIAS

#define FPUC_EM 0x3f
#define FPUC_IM 0x01
#define FPUC_DM 0x02
#define FPUC_ZM 0x04
#define FPUC_OM 0x08
#define FPUC_UM 0x10

#define floatx80_lg2 make_floatx80(0x3ffd, 0x9a209a84fbcff799LL)
#define floatx80_l2e make_floatx80(0x3fff, 0xb8aa3b295c17f0bcLL)
#define floatx80_l2t make_floatx80(0x4000, 0xd49a784bcd1b8afeLL)

static void cpu_clear_ignne(CPUX86State *env)
{
    env->hflags2 &= ~HF2_IGNNE_MASK;
}

void cpu_set_ignne(CPUX86State *env)
{
    env->hflags2 |= HF2_IGNNE_MASK;
    /*
     * We get here in response to a write to port F0h.  The chipset should
     * deassert FP_IRQ and FERR# instead should stay signaled until FPSW_SE is
     * cleared, because FERR# and FP_IRQ are two separate pins on real
     * hardware.  However, we don't model FERR# as a qemu_irq, so we just
     * do directly what the chipset would do, i.e. deassert FP_IRQ.
     */
    // qemu_irq_lower(ferr_irq);
}


static inline void fpush(CPUX86State *env)
{
    env->fpstt = (env->fpstt - 1) & 7;
    env->fptags[env->fpstt] = 0; /* validate stack entry */
}

static inline void fpop(CPUX86State *env)
{
    env->fptags[env->fpstt] = 1; /* invalidate stack entry */
    env->fpstt = (env->fpstt + 1) & 7;
}

static inline floatx80 helper_fldt(CPUX86State *env, target_ulong ptr,
                                   uintptr_t retaddr)
{
    CPU_LDoubleU temp;

    temp.l.lower = cpu_ldq_data_ra(env, ptr, retaddr);
    temp.l.upper = cpu_lduw_data_ra(env, ptr + 8, retaddr);
    return temp.d;
}

static inline void helper_fstt(CPUX86State *env, floatx80 f, target_ulong ptr,
                               uintptr_t retaddr)
{
    CPU_LDoubleU temp;

    temp.d = f;
    cpu_stq_data_ra(env, ptr, temp.l.lower, retaddr);
    cpu_stw_data_ra(env, ptr + 8, temp.l.upper, retaddr);
}

/* x87 FPU helpers */

static void fpu_set_exception(CPUX86State *env, int mask)
{
    env->fpus |= mask;
    if (env->fpus & (~env->fpuc & FPUC_EM)) {
        env->fpus |= FPUS_SE | FPUS_B;
    }
}

/*
 * x87 status of one operation. SoftFloat's flags become IE, ZE, OE, UE and
 * PE. DE reports a denormal or pseudo-denormal operand unless a NaN
 * operand, an invalid operation or a division by zero takes priority.
 * C1 reports a result rounded up in magnitude and is clear otherwise.
 */
static inline bool x87_denormal(floatx80 a)
{
    return (a.high & 0x7fff) == 0 && a.low != 0;
}

static inline bool x87_denormal_operands(floatx80 a, floatx80 b)
{
    return (x87_denormal(a) || x87_denormal(b)) && !floatx80_is_any_nan(a) &&
           !floatx80_is_any_nan(b);
}

/* SoftFloat's x87 flags hold only the current operation's: nothing else
 * reads them, so they are cleared rather than saved and merged. */
static inline void x87_begin(CPUX86State *env)
{
    set_float_exception_flags(0, &env->fp_status);
    env->fp_status.floatx80_rounded_up = 0;
}

/*
 * Reports the operation's exceptions and returns them. When one of those in
 * cancel is raised and unmasked, the processor stops before delivering a
 * result: it reports only those exceptions, leaves C1 clear, and the
 * instruction neither writes its destination nor stores nor pops. IE, DE
 * and ZE cancel an operation; a load converts its operand regardless of
 * DE.
 */
static int x87_end_cancel(CPUX86State *env, bool denormal, bool rounded_up,
                          int cancel)
{
    uint8_t flags = get_float_exception_flags(&env->fp_status);
    int fsw = 0;

    if (likely(!flags && !denormal)) {
        /* Exact: nothing to report, and no rounding up. */
        env->fpus &= ~FPUS_C1;
        return 0;
    }

    if (flags & float_flag_invalid) {
        fsw |= FPUS_IE;
    } else if (flags & float_flag_divbyzero) {
        fsw |= FPUS_ZE;
    } else if (denormal) {
        fsw |= FPUS_DE;
    }
    if (flags & float_flag_overflow) {
        fsw |= FPUS_OE;
    }
    if (flags & float_flag_underflow) {
        fsw |= FPUS_UE;
    }
    if (flags & float_flag_inexact) {
        fsw |= FPUS_PE;
    }
    if (fsw & cancel & ~env->fpuc) {
        fsw &= cancel;
        rounded_up = false;
        env->fpu_cancel = true;
    }
    env->fpus = (env->fpus & ~FPUS_C1) | (rounded_up ? FPUS_C1 : 0);
    if (fsw) {
        fpu_set_exception(env, fsw);
    }
    return fsw;
}

static int x87_end(CPUX86State *env, bool denormal, bool rounded_up)
{
    return x87_end_cancel(env, denormal, rounded_up,
                          FPUS_IE | FPUS_DE | FPUS_ZE);
}

/*
 * With OE or UE unmasked, a register result that overflows or is tiny is
 * delivered with its exponent moved into range by 3 * 2^13, down for an
 * overflow and up for an underflow, then rounded by FCW.PC and FCW.RC. r is
 * the bounded result of op; when it calls for that, the result is
 * recomputed from the exact value, and SoftFloat's flags become those of
 * the new rounding: OE or UE, with PE when it was inexact.
 */
static floatx80 x87_rebias(CPUX86State *env,
                           floatx80 (*op)(floatx80, floatx80, float_status *),
                           floatx80 a, floatx80 b, floatx80 r)
{
    uint8_t flags = get_float_exception_flags(&env->fp_status);
    X87Wide wa, wb, w;
    bool overflow;

    if (flags & float_flag_invalid) {
        return r;
    }
    if (!(env->fpuc & FPUC_OM) && (flags & float_flag_overflow)) {
        overflow = true;
    } else if (!(env->fpuc & FPUC_UM) &&
               ((flags & float_flag_underflow) ||
                (!(r.high & 0x7fff) && r.low))) {
        overflow = false;
    } else {
        return r;
    }
    wa = x87w_from_floatx80(a);
    wb = x87w_from_floatx80(b);
    if (op == floatx80_add) {
        w = x87w_add(wa, wb);
    } else if (op == floatx80_sub) {
        w = x87w_sub(wa, wb);
    } else if (op == floatx80_mul) {
        w = x87w_mul(wa, wb);
    } else {
        w = x87w_div_exact(wa, wb);
    }
    w.exp += overflow ? -0x6000 : 0x6000;
    set_float_exception_flags(0, &env->fp_status);
    env->fp_status.floatx80_rounded_up = 0;
    r = roundAndPackFloatx80(env->fp_status.floatx80_rounding_precision,
                             w.neg, w.exp + 0x3fff, w.hi, w.lo,
                             &env->fp_status);
    flags = get_float_exception_flags(&env->fp_status) & float_flag_inexact;
    set_float_exception_flags(
        flags | (overflow ? float_flag_overflow : float_flag_underflow),
        &env->fp_status);
    return r;
}

/* Arithmetic on two operands; b may be FT0 loaded from memory. The common
 * case, an exact result from operands with nonzero exponents, needs no
 * status beyond clearing C1. */
/* With UE unmasked, an exact result that is tiny moves into range too. */
static floatx80 x87_rebias_tiny(CPUX86State *env, floatx80 r)
{
    X87Wide w;

    if ((env->fpuc & FPUC_UM) || (r.high & 0x7fff) || !r.low) {
        return r;
    }
    w = x87w_from_floatx80(r);
    r = roundAndPackFloatx80(80, w.neg, w.exp + 0x6000 + 0x3fff, w.hi, w.lo,
                             &env->fp_status);
    float_raise(float_flag_underflow, &env->fp_status);
    return r;
}

/*
 * Instructions with several results, or that pop by themselves, restore
 * the register stack when an operation cancels them. Saving it is needed
 * only while IE, DE or ZE is unmasked.
 */
typedef struct X87Undo {
    bool armed;
    unsigned int top;
    uint8_t tags[8];
    FPReg regs[8];
} X87Undo;

static inline void x87_undo_arm(CPUX86State *env, X87Undo *u)
{
    u->armed = (~env->fpuc & (FPUC_IM | FPUC_DM | FPUC_ZM)) != 0;
    if (unlikely(u->armed)) {
        u->top = env->fpstt;
        memcpy(u->tags, env->fptags, sizeof(u->tags));
        memcpy(u->regs, env->fpregs, sizeof(u->regs));
    }
}

static inline void x87_undo_settle(CPUX86State *env, const X87Undo *u)
{
    if (unlikely(u->armed && env->fpu_cancel)) {
        env->fpstt = u->top;
        memcpy(env->fptags, u->tags, sizeof(u->tags));
        memcpy(env->fpregs, u->regs, sizeof(u->regs));
    }
}

/* Defines helper_NAME around x87_NAME, the body that follows. */
#define X87_UNDOABLE_HELPER(name)                                            \
    static void x87_##name(CPUX86State *env);                                \
    void helper_##name(CPUX86State *env)                                     \
    {                                                                        \
        X87Undo undo;                                                        \
                                                                             \
        x87_undo_arm(env, &undo);                                            \
        x87_##name(env);                                                     \
        x87_undo_settle(env, &undo);                                         \
    }                                                                        \
    static void x87_##name(CPUX86State *env)

/* The rare part of x87_arith: exceptions, denormal operands and results
 * moved into range. It stays out of line so that every arithmetic helper's
 * common path stays small. */
static QEMU_NOINLINE void x87_arith_slow(CPUX86State *env,
                                         floatx80 (*op)(floatx80, floatx80,
                                                        float_status *),
                                         floatx80 a, floatx80 b,
                                         bool b_denormal, floatx80 r,
                                         floatx80 *dst)
{
    r = x87_rebias(env, op, a, b, r);
    x87_end(env,
            x87_denormal_operands(a, b) ||
                (b_denormal && !floatx80_is_any_nan(a)),
            env->fp_status.floatx80_rounded_up);
    if (!env->fpu_cancel) {
        *dst = r;
    }
}

static inline void x87_arith(CPUX86State *env,
                             floatx80 (*op)(floatx80, floatx80,
                                            float_status *),
                             floatx80 a, floatx80 b, bool b_denormal,
                             floatx80 *dst)
{
    floatx80 r;

    x87_begin(env);
    r = op(a, b, &env->fp_status);
    /* An exact denormal result still matters to an unmasked UE. */
    if (likely(!get_float_exception_flags(&env->fp_status) &&
               (a.high & 0x7fff) && (b.high & 0x7fff) && !b_denormal &&
               ((r.high & 0x7fff) || !r.low))) {
        env->fpus &= ~FPUS_C1;
        *dst = r;
        return;
    }
    x87_arith_slow(env, op, a, b, b_denormal, r, dst);
}

static inline bool x87_empty(CPUX86State *env, int st_index)
{
    return env->fptags[(env->fpstt + st_index) & 7] != 0;
}

/*
 * Reading an empty register (underflow) or pushing onto a register in use
 * (overflow) raises IE and SF, with C1 set for an overflow. With IE
 * masked the operation stores the QNaN indefinite as its result; with IE
 * unmasked it changes no register. Returns whether IE is masked.
 */
static bool x87_stack_fault(CPUX86State *env, bool overflow)
{
    env->fpus = (env->fpus & ~FPUS_C1) | (overflow ? FPUS_C1 : 0);
    fpu_set_exception(env, FPUS_IE | FPUS_SF);
    if (!(env->fpuc & FPUC_IM)) {
        env->fpu_cancel = true;
        return false;
    }
    return true;
}

static inline floatx80 x87_indefinite(CPUX86State *env)
{
    return floatx80_default_nan(&env->fp_status);
}

/* Writing a register makes it valid. */
static inline void x87_set(CPUX86State *env, int st_index, floatx80 value)
{
    int phys = (env->fpstt + st_index) & 7;

    env->fpregs[phys].d = value;
    env->fptags[phys] = 0;
}

static inline void x87_push(CPUX86State *env, floatx80 value)
{
    env->fpstt = (env->fpstt - 1) & 7;
    x87_set(env, 0, value);
}

/* Checks the register a push writes. Returns true when the push goes
 * ahead with the caller's value; on an overflow it pushes the QNaN
 * indefinite itself if IE is masked and returns false. */
static bool x87_push_ok(CPUX86State *env)
{
    if (env->fptags[(env->fpstt - 1) & 7]) {
        return true;
    }
    if (x87_stack_fault(env, true)) {
        x87_push(env, x87_indefinite(env));
    }
    return false;
}

/* The stack fault of x87_operands_ok, out of line so that a small helper's
 * common path falls straight through. */
static QEMU_NOINLINE bool x87_operands_fault(CPUX86State *env, int dst)
{
    if (x87_stack_fault(env, false)) {
        x87_set(env, dst, x87_indefinite(env));
    }
    return false;
}

/* Checks the operands of an operation whose result replaces ST(dst).
 * Returns true when they are present; on an underflow it stores the QNaN
 * indefinite in ST(dst) itself if IE is masked and returns false. */
static inline bool x87_operands_ok(CPUX86State *env, bool empty, int dst)
{
    if (likely(!empty)) {
        return true;
    }
    return x87_operands_fault(env, dst);
}

/* FXTRACT, FPTAN and FSINCOS replace ST0 and push a second result. A
 * fault leaves the QNaN indefinite in both when IE is masked. */
static bool x87_replace_and_push_ok(CPUX86State *env)
{
    const bool empty = x87_empty(env, 0);
    /* An empty ST0 is an underflow even when the push would overflow. */
    const bool overflow = !empty && !env->fptags[(env->fpstt - 1) & 7];

    if (!overflow && !empty) {
        return true;
    }
    if (x87_stack_fault(env, overflow)) {
        x87_set(env, 0, x87_indefinite(env));
        x87_push(env, x87_indefinite(env));
    }
    return false;
}

/* FYL2X, FYL2XP1 and FPATAN replace ST1 and pop. */
static bool x87_replace_st1_and_pop_ok(CPUX86State *env)
{
    if (!x87_empty(env, 0) && !x87_empty(env, 1)) {
        return true;
    }
    if (x87_stack_fault(env, false)) {
        x87_set(env, 1, x87_indefinite(env));
        fpop(env);
    }
    return false;
}

/* Rounding up in magnitude for a conversion from a, judged by its exact
 * result value r. */
static bool x87_rounded_up(CPUX86State *env, floatx80 a, floatx80 r)
{
    if (!(get_float_exception_flags(&env->fp_status) & float_flag_inexact) ||
        floatx80_is_any_nan(a) || floatx80_is_any_nan(r)) {
        return false;
    }
    return floatx80_lt_quiet(floatx80_abs(a), floatx80_abs(r),
                             &env->fp_status);
}

/*
 * ES and B report an exception flag that the control word leaves unmasked;
 * loading either word recomputes them. While the control word unmasks an
 * exception and CR0.NE is set, translated x87 and MMX instructions check
 * for a pending exception, which the next waiting one raises as #MF.
 */
void x86_update_x87_exceptions(CPUX86State *env)
{
    if (env->fpus & ~env->fpuc & 0x3f) {
        env->fpus |= FPUS_SE | FPUS_B;
    } else {
        env->fpus &= ~(FPUS_SE | FPUS_B);
    }
}

void helper_x87_pending(CPUX86State *env)
{
    /* Without CR0.NE the processor signals the error externally instead,
     * which nothing here receives. */
    if (env->cr[0] & CR0_NE_MASK) {
        raise_exception_ra(env, EXCP10_COPR, GETPC());
    }
}

static void fpu_raise_exception(CPUX86State *env, uintptr_t retaddr)
{
    if (env->cr[0] & CR0_NE_MASK) {
        raise_exception_ra(env, EXCP10_COPR, retaddr);
    }
}

/* The status of a memory operand's conversion. With ST0 empty the
 * operation has a stack fault to report, and a signaling operand does not
 * come before that: an unmasked IE would otherwise stop the instruction
 * here, with SF clear. */
static inline void x87_operand_end(CPUX86State *env)
{
    if (unlikely(get_float_exception_flags(&env->fp_status)) &&
        x87_empty(env, 0)) {
        return;
    }
    x87_end(env, false, false);
}

void helper_flds_FT0(CPUX86State *env, uint32_t val)
{
    union {
        float32 f;
        uint32_t i;
    } u;

    x87_begin(env);

    u.i = val;
    FT0 = float32_to_floatx80(u.f, &env->fp_status);
    /* An SNaN operand stays signaling, so that the operation returns a
     * QNaN in ST0 rather than the larger quieted payload. Only an operand
     * with every exponent bit set can be one. */
    if (unlikely((val & 0x7f800000) == 0x7f800000) &&
        float32_is_signaling_nan(u.f, &env->fp_status)) {
        FT0.low &= ~(UINT64_C(1) << 62);
    }
    /* The operation decides DE, which a NaN in ST0 supersedes. */
    env->ft0_denormal = float32_is_denormal(u.f);
    env->ft0_empty = false;
    x87_operand_end(env);
}

void helper_fldl_FT0(CPUX86State *env, uint64_t val)
{
    union {
        float64 f;
        uint64_t i;
    } u;

    x87_begin(env);

    u.i = val;
    FT0 = float64_to_floatx80(u.f, &env->fp_status);
    if (unlikely((val & UINT64_C(0x7ff0000000000000)) ==
                 UINT64_C(0x7ff0000000000000)) &&
        float64_is_signaling_nan(u.f, &env->fp_status)) {
        FT0.low &= ~(UINT64_C(1) << 62);
    }
    env->ft0_denormal = float64_is_denormal(u.f);
    env->ft0_empty = false;
    x87_operand_end(env);
}

void helper_fildl_FT0(CPUX86State *env, int32_t val)
{
    FT0 = int32_to_floatx80(val, &env->fp_status);
    env->ft0_denormal = false;
    env->ft0_empty = false;
}

void helper_flds_ST0(CPUX86State *env, uint32_t val)
{
    union {
        float32 f;
        uint32_t i;
    } u;

    floatx80 v;

    if (!x87_push_ok(env)) {
        return;
    }
    x87_begin(env);
    u.i = val;
    v = float32_to_floatx80(u.f, &env->fp_status);
    /* A signaling NaN raises IE, and an unmasked IE cancels the load; DE
     * does not. */
    x87_end_cancel(env, float32_is_denormal(u.f), false, FPUS_IE);
    if (!env->fpu_cancel) {
        x87_push(env, v);
    }
}

void helper_fldl_ST0(CPUX86State *env, uint64_t val)
{
    union {
        float64 f;
        uint64_t i;
    } u;

    floatx80 v;

    if (!x87_push_ok(env)) {
        return;
    }
    x87_begin(env);
    u.i = val;
    v = float64_to_floatx80(u.f, &env->fp_status);
    /* A signaling NaN raises IE, and an unmasked IE cancels the load; DE
     * does not. */
    x87_end_cancel(env, float64_is_denormal(u.f), false, FPUS_IE);
    if (!env->fpu_cancel) {
        x87_push(env, v);
    }
}

void helper_fildl_ST0(CPUX86State *env, int32_t val)
{
    if (x87_push_ok(env)) {
        x87_push(env, int32_to_floatx80(val, &env->fp_status));
        env->fpus &= ~FPUS_C1;
    }
}

void helper_fildll_ST0(CPUX86State *env, int64_t val)
{
    if (x87_push_ok(env)) {
        x87_push(env, int64_to_floatx80(val, &env->fp_status));
        env->fpus &= ~FPUS_C1;
    }
}

/*
 * The status of FST to m32 or m64. With OE or UE unmasked, a result that
 * overflows or is tiny there is not stored, nor is the stack popped, and
 * only that exception is reported.
 */
static void x87_store_end(CPUX86State *env, bool tiny, bool rounded_up)
{
    uint8_t flags = get_float_exception_flags(&env->fp_status);

    if (!(flags & float_flag_invalid)) {
        if (!(env->fpuc & FPUC_OM) && (flags & float_flag_overflow)) {
            set_float_exception_flags(float_flag_overflow, &env->fp_status);
        } else if (!(env->fpuc & FPUC_UM) &&
                   ((flags & float_flag_underflow) || tiny)) {
            set_float_exception_flags(float_flag_underflow, &env->fp_status);
        }
    }
    x87_end_cancel(env, false, rounded_up,
                   FPUS_IE | FPUS_DE | FPUS_ZE | FPUS_OE | FPUS_UE);
}

/* An exact store to m32 or m64 reports nothing and clears C1, unless its
 * denormal result meets an unmasked UE. Only the rest needs to know
 * whether the result was rounded up. */
static inline bool x87_store_exact(CPUX86State *env, bool tiny)
{
    if (likely(!get_float_exception_flags(&env->fp_status) &&
               (!tiny || (env->fpuc & FPUC_UM)))) {
        env->fpus &= ~FPUS_C1;
        return true;
    }
    return false;
}

/*
 * A store reports its exceptions once its memory is written: one that
 * faults leaves the status word as it was. The helpers that convert for a
 * store in translated code keep the status word as it was on entry and
 * leave the new one in fpus_store, which translated code installs after
 * the store.
 */
static inline void x87_store_defer(CPUX86State *env, uint16_t before)
{
    env->fpus_store = env->fpus;
    env->fpus = before;
}

uint32_t helper_fsts_ST0(CPUX86State *env)
{
    const uint16_t before = env->fpus;
    union {
        float32 f;
        uint32_t i;
    } u;


    if (x87_empty(env, 0)) {
        x87_stack_fault(env, false);
        x87_store_defer(env, before);
        return float32_default_nan(&env->fp_status);
    }
    x87_begin(env);
    u.f = floatx80_to_float32(ST0, &env->fp_status);
    if (!x87_store_exact(env, float32_is_denormal(u.f))) {
        x87_store_end(env, float32_is_denormal(u.f),
                      x87_rounded_up(env, ST0,
                                     float32_to_floatx80(u.f,
                                                         &env->fp_status)));
    }
    x87_store_defer(env, before);
    return u.i;
}

uint64_t helper_fstl_ST0(CPUX86State *env)
{
    const uint16_t before = env->fpus;
    union {
        float64 f;
        uint64_t i;
    } u;


    if (x87_empty(env, 0)) {
        x87_stack_fault(env, false);
        x87_store_defer(env, before);
        return float64_default_nan(&env->fp_status);
    }
    x87_begin(env);
    u.f = floatx80_to_float64(ST0, &env->fp_status);
    if (!x87_store_exact(env, float64_is_denormal(u.f))) {
        x87_store_end(env, float64_is_denormal(u.f),
                      x87_rounded_up(env, ST0,
                                     float64_to_floatx80(u.f,
                                                         &env->fp_status)));
    }
    x87_store_defer(env, before);
    return u.i;
}

/*
 * FIST and FISTTP. A result outside the destination raises IE alone and
 * stores the integer indefinite; otherwise PE reports an inexact result
 * and C1 a result rounded up in magnitude.
 */
static int64_t x87_to_int(CPUX86State *env, int bits, bool truncate)
{
    const uint16_t before = env->fpus;
    int64_t min = -(INT64_C(1) << (bits - 1)), max = -(min + 1);
    int64_t val;
    bool rounded_up = false;

    if (x87_empty(env, 0)) {
        /* The integer indefinite. */
        x87_stack_fault(env, false);
        x87_store_defer(env, before);
        return min;
    }
    x87_begin(env);

    if (bits == 64) {
        val = truncate ? floatx80_to_int64_round_to_zero(ST0, &env->fp_status)
                       : floatx80_to_int64(ST0, &env->fp_status);
    } else {
        val = truncate ? floatx80_to_int32_round_to_zero(ST0, &env->fp_status)
                       : floatx80_to_int32(ST0, &env->fp_status);
    }
    if ((get_float_exception_flags(&env->fp_status) & float_flag_invalid) ||
        val < min || val > max) {
        set_float_exception_flags(float_flag_invalid, &env->fp_status);
        val = min;
    } else if (!truncate) {
        rounded_up =
            x87_rounded_up(env, ST0, int64_to_floatx80(val, &env->fp_status));
    }
    x87_end(env, false, rounded_up);
    x87_store_defer(env, before);
    return val;
}

int32_t helper_fist_ST0(CPUX86State *env)
{
    return x87_to_int(env, 16, false);
}

int32_t helper_fistl_ST0(CPUX86State *env)
{
    return x87_to_int(env, 32, false);
}

int64_t helper_fistll_ST0(CPUX86State *env)
{
    return x87_to_int(env, 64, false);
}

int32_t helper_fistt_ST0(CPUX86State *env)
{
    return x87_to_int(env, 16, true);
}

int32_t helper_fisttl_ST0(CPUX86State *env)
{
    return x87_to_int(env, 32, true);
}

int64_t helper_fisttll_ST0(CPUX86State *env)
{
    return x87_to_int(env, 64, true);
}

void helper_fldt_ST0(CPUX86State *env, target_ulong ptr)
{
    floatx80 value = helper_fldt(env, ptr, GETPC());

    if (x87_push_ok(env)) {
        x87_push(env, value);
        env->fpus &= ~FPUS_C1;
    }
}

/* FSTP of an 80-bit value writes nothing when its operand faults. Its low
 * eight bytes go in one store, which a page refuses as a whole, and its
 * top two in another. Only when the eight end in one page and the two
 * reach into the next can the first store go through and the second
 * fault: both are tried first then, the low one first, where FBSTP tries
 * its top two first. A hook on the fault sees the value of the part. */
static inline void fstt_check(CPUX86State *env, floatx80 f, target_ulong ptr,
                              uintptr_t ra)
{
    if (unlikely(((ptr + 9) ^ (ptr + 7)) & TARGET_PAGE_MASK)) {
        CPU_LDoubleU temp;

        temp.d = f;
        if (!x86_evex_store_preflight(env, ptr, 8, temp.l.lower, ra) ||
            !x86_evex_store_preflight(env, ptr + 8, 2, temp.l.upper, ra)) {
            cpu_loop_exit_restore(env_cpu(env), ra);
        }
    }
}

void helper_fstt_ST0(CPUX86State *env, target_ulong ptr)
{
    if (x87_empty(env, 0)) {
        /* the store first: when it faults the status word stays as it was */
        if (env->fpuc & FPUC_IM) {
            fstt_check(env, x87_indefinite(env), ptr, GETPC());
            helper_fstt(env, x87_indefinite(env), ptr, GETPC());
        }
        x87_stack_fault(env, false);
        return;
    }
    fstt_check(env, ST0, ptr, GETPC());
    helper_fstt(env, ST0, ptr, GETPC());
    env->fpus &= ~FPUS_C1;
}

void helper_fpush(CPUX86State *env)
{
    fpush(env);
    env->fpus &= ~FPUS_C1;
}

void helper_fpop(CPUX86State *env)
{
    fpop(env);
}

/* Translated code pops through this while an exception is unmasked. */
void helper_fpop_unless_cancelled(CPUX86State *env)
{
    if (!env->fpu_cancel) {
        fpop(env);
    }
}

/* Where the SDM leaves condition codes undefined, the processor keeps
 * them: FDECSTP, FINCSTP, FFREE and FFREEP clear C1 alone. */
void helper_fdecstp(CPUX86State *env)
{
    env->fpstt = (env->fpstt - 1) & 7;
    env->fpus &= ~FPUS_C1;
}

void helper_fincstp(CPUX86State *env)
{
    env->fpstt = (env->fpstt + 1) & 7;
    env->fpus &= ~FPUS_C1;
}

/* FPU move */

void helper_ffree_STN(CPUX86State *env, int st_index)
{
    env->fptags[(env->fpstt + st_index) & 7] = 1;
    env->fpus &= ~FPUS_C1;
}

void helper_fmov_ST0_FT0(CPUX86State *env)
{
    ST0 = FT0;
}

void helper_fmov_FT0_STN(CPUX86State *env, int st_index)
{
    FT0 = ST(st_index);
    env->ft0_denormal = false;
    env->ft0_empty = x87_empty(env, st_index);
}

void helper_fmov_ST0_STN(CPUX86State *env, int st_index)
{
    ST0 = ST(st_index);
}

/* D9 D8+i stores ST0 in ST(i) and pops like FSTP, but an empty ST0 is no
 * stack fault: nothing is stored and the pop alone happens. */
void helper_fstpnce_STN(CPUX86State *env, int st_index)
{
    if (!x87_empty(env, 0)) {
        x87_set(env, st_index, ST0);
    }
    env->fpus &= ~FPUS_C1;
    fpop(env);
}

void helper_fmov_STN_ST0(CPUX86State *env, int st_index)
{
    if (x87_operands_ok(env, x87_empty(env, 0), st_index)) {
        x87_set(env, st_index, ST0);
        env->fpus &= ~FPUS_C1;
    }
}

/* FLD ST(i): the source is read before the push. An empty source is a
 * stack underflow, with C1 clear, even when the push would overflow. */
void helper_fld_ST0_STN(CPUX86State *env, int st_index)
{
    floatx80 value = ST(st_index);

    if (x87_empty(env, st_index)) {
        if (x87_stack_fault(env, false)) {
            x87_push(env, x87_indefinite(env));
        }
        return;
    }
    if (!x87_push_ok(env)) {
        return;
    }
    x87_push(env, value);
    env->fpus &= ~FPUS_C1;
}

/* FCMOVcc checks both registers whether or not the condition holds. */
void helper_fcmov_ST0_STN(CPUX86State *env, int st_index, uint32_t cond)
{
    if (x87_operands_ok(env, x87_empty(env, 0) || x87_empty(env, st_index),
                        0)) {
        /* C1 stays as it was. */
        if (cond) {
            ST0 = ST(st_index);
        }
    }
}

void helper_fxchg_ST0_STN(CPUX86State *env, int st_index)
{
    floatx80 tmp;

    if (x87_empty(env, 0) || x87_empty(env, st_index)) {
        /* Masked, an empty register takes the QNaN indefinite first. */
        if (!x87_stack_fault(env, false)) {
            return;
        }
        if (x87_empty(env, 0)) {
            x87_set(env, 0, x87_indefinite(env));
        }
        if (x87_empty(env, st_index)) {
            x87_set(env, st_index, x87_indefinite(env));
        }
    } else {
        env->fpus &= ~FPUS_C1;
    }
    tmp = ST(st_index);
    ST(st_index) = ST0;
    ST0 = tmp;
}

/* FPU operations */

static const int fcom_ccval[4] = {0x0100, 0x4000, 0x0000, 0x4500};

static int x87_compare(CPUX86State *env, bool quiet)
{
    int ret;

    if (x87_empty(env, 0) || env->ft0_empty) {
        /* A stack fault compares as unordered. */
        x87_stack_fault(env, false);
        return float_relation_unordered;
    }
    x87_begin(env);
    ret = quiet ? floatx80_compare_quiet(ST0, FT0, &env->fp_status)
                : floatx80_compare(ST0, FT0, &env->fp_status);

    x87_end(env,
            x87_denormal_operands(ST0, FT0) ||
                (env->ft0_denormal && !floatx80_is_any_nan(ST0)),
            false);
    return ret;
}

void helper_fcom_ST0_FT0(CPUX86State *env)
{
    int ret = x87_compare(env, false);

    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
}

void helper_fucom_ST0_FT0(CPUX86State *env)
{
    int ret = x87_compare(env, true);

    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
}

static const int fcomi_ccval[4] = {CC_C, CC_Z, 0, CC_Z | CC_P | CC_C};

/* FCOMI and FUCOMI clear C1 only when the stack faults. */
static int x87_compare_keep_c1(CPUX86State *env, bool quiet)
{
    const uint16_t c1 = env->fpus & FPUS_C1;
    const bool fault = x87_empty(env, 0) || env->ft0_empty;
    int ret = x87_compare(env, quiet);

    if (!fault) {
        env->fpus = (env->fpus & ~FPUS_C1) | c1;
    }
    return ret;
}

void helper_fcomi_ST0_FT0(CPUX86State *env)
{
    int ret = x87_compare_keep_c1(env, false);

    /* OF, SF, and AF are unconditionally cleared to zero. */
    CC_SRC = fcomi_ccval[ret + 1];
}

void helper_fucomi_ST0_FT0(CPUX86State *env)
{
    int ret = x87_compare_keep_c1(env, true);

    /* OF, SF, and AF are unconditionally cleared to zero. */
    CC_SRC = fcomi_ccval[ret + 1];
}

/* FT0 may hold a memory operand whose denormal form the load normalized,
 * or a copy of a register that was empty. */
static void x87_arith_ft0(CPUX86State *env,
                          floatx80 (*op)(floatx80, floatx80, float_status *),
                          bool reverse)
{
    floatx80 a, b, r;

    /* An unmasked exception in loading the memory operand cancelled the
     * instruction. */
    if (env->fpu_cancel ||
        !x87_operands_ok(env, x87_empty(env, 0) || env->ft0_empty, 0)) {
        return;
    }
    x87_begin(env);
    a = reverse ? FT0 : ST0;
    b = reverse ? ST0 : FT0;
    r = op(a, b, &env->fp_status);
    /* The common case, as in x87_arith: exact, from normal operands, and
     * not tiny. */
    if (likely(!get_float_exception_flags(&env->fp_status) &&
               (a.high & 0x7fff) && (b.high & 0x7fff) &&
               !env->ft0_denormal && ((r.high & 0x7fff) || !r.low))) {
        env->fpus &= ~FPUS_C1;
        ST0 = r;
        return;
    }
    r = x87_rebias(env, op, a, b, r);
    x87_end(env,
            x87_denormal_operands(ST0, FT0) ||
                (env->ft0_denormal && !floatx80_is_any_nan(ST0)),
            env->fp_status.floatx80_rounded_up);
    if (!env->fpu_cancel) {
        ST0 = r;
    }
}

void helper_fadd_ST0_FT0(CPUX86State *env)
{
    x87_arith_ft0(env, floatx80_add, false);
}

void helper_fmul_ST0_FT0(CPUX86State *env)
{
    x87_arith_ft0(env, floatx80_mul, false);
}

void helper_fsub_ST0_FT0(CPUX86State *env)
{
    x87_arith_ft0(env, floatx80_sub, false);
}

void helper_fsubr_ST0_FT0(CPUX86State *env)
{
    x87_arith_ft0(env, floatx80_sub, true);
}

void helper_fdiv_ST0_FT0(CPUX86State *env)
{
    x87_arith_ft0(env, floatx80_div, false);
}

void helper_fdivr_ST0_FT0(CPUX86State *env)
{
    x87_arith_ft0(env, floatx80_div, true);
}

/* fp operations between STN and ST0 */

/* ST0 op ST(i) in one helper, without copying ST(i) to FT0 first. */
static inline void x87_arith_st0(CPUX86State *env,
                                 floatx80 (*op)(floatx80, floatx80,
                                                float_status *),
                                 int st_index, bool reverse)
{
    unsigned top = env->fpstt, other = (top + st_index) & 7;
    floatx80 a, b;

    if (unlikely(env->fptags[top] || env->fptags[other])) {
        x87_operands_ok(env, true, 0);
        return;
    }
    a = env->fpregs[top].d;
    b = env->fpregs[other].d;
    x87_arith(env, op, reverse ? b : a, reverse ? a : b, false,
              &env->fpregs[top].d);
}

void helper_fadd_ST0_STN(CPUX86State *env, int st_index)
{
    x87_arith_st0(env, floatx80_add, st_index, false);
}

void helper_fmul_ST0_STN(CPUX86State *env, int st_index)
{
    x87_arith_st0(env, floatx80_mul, st_index, false);
}

void helper_fsub_ST0_STN(CPUX86State *env, int st_index)
{
    x87_arith_st0(env, floatx80_sub, st_index, false);
}

void helper_fsubr_ST0_STN(CPUX86State *env, int st_index)
{
    x87_arith_st0(env, floatx80_sub, st_index, true);
}

void helper_fdiv_ST0_STN(CPUX86State *env, int st_index)
{
    x87_arith_st0(env, floatx80_div, st_index, false);
}

void helper_fdivr_ST0_STN(CPUX86State *env, int st_index)
{
    x87_arith_st0(env, floatx80_div, st_index, true);
}

void helper_fadd_STN_ST0(CPUX86State *env, int st_index)
{
    if (x87_operands_ok(env, x87_empty(env, st_index) || x87_empty(env, 0),
                        st_index)) {
        x87_arith(env, floatx80_add, ST(st_index), ST0, false, &ST(st_index));
    }
}

void helper_fmul_STN_ST0(CPUX86State *env, int st_index)
{
    if (x87_operands_ok(env, x87_empty(env, st_index) || x87_empty(env, 0),
                        st_index)) {
        x87_arith(env, floatx80_mul, ST(st_index), ST0, false, &ST(st_index));
    }
}

void helper_fsub_STN_ST0(CPUX86State *env, int st_index)
{
    if (x87_operands_ok(env, x87_empty(env, st_index) || x87_empty(env, 0),
                        st_index)) {
        x87_arith(env, floatx80_sub, ST(st_index), ST0, false, &ST(st_index));
    }
}

void helper_fsubr_STN_ST0(CPUX86State *env, int st_index)
{
    if (x87_operands_ok(env, x87_empty(env, st_index) || x87_empty(env, 0),
                        st_index)) {
        x87_arith(env, floatx80_sub, ST0, ST(st_index), false, &ST(st_index));
    }
}

void helper_fdiv_STN_ST0(CPUX86State *env, int st_index)
{
    if (x87_operands_ok(env, x87_empty(env, st_index) || x87_empty(env, 0),
                        st_index)) {
        x87_arith(env, floatx80_div, ST(st_index), ST0, false, &ST(st_index));
    }
}

void helper_fdivr_STN_ST0(CPUX86State *env, int st_index)
{
    if (x87_operands_ok(env, x87_empty(env, st_index) || x87_empty(env, 0),
                        st_index)) {
        x87_arith(env, floatx80_div, ST0, ST(st_index), false, &ST(st_index));
    }
}

/* misc FPU operations */
void helper_fchs_ST0(CPUX86State *env)
{
    if (x87_operands_ok(env, x87_empty(env, 0), 0)) {
        ST0 = floatx80_chs(ST0);
        env->fpus &= ~FPUS_C1;
    }
}

void helper_fabs_ST0(CPUX86State *env)
{
    if (x87_operands_ok(env, x87_empty(env, 0), 0)) {
        ST0 = floatx80_abs(ST0);
        env->fpus &= ~FPUS_C1;
    }
}

/*
 * The constants push themselves. FLDL2T, FLDL2E, FLDPI, FLDLG2 and FLDLN2
 * round an internal value by FCW.RC without reporting PE or C1.
 */
static void x87_push_constant(CPUX86State *env, floatx80 nearest,
                              floatx80 down, floatx80 up)
{
    if (x87_push_ok(env)) {
        int rc = env->fpuc & FPU_RC_MASK;

        x87_push(env, rc == FPU_RC_UP                          ? up
                      : rc == FPU_RC_DOWN || rc == FPU_RC_CHOP ? down
                                                               : nearest);
        env->fpus &= ~FPUS_C1;
    }
}

void helper_fld1_ST0(CPUX86State *env)
{
    floatx80 one = make_floatx80(0x3fff, 0x8000000000000000ULL);

    x87_push_constant(env, one, one, one);
}

void helper_fldl2t_ST0(CPUX86State *env)
{
    x87_push_constant(env, make_floatx80(0x4000, 0xd49a784bcd1b8afeULL),
                      make_floatx80(0x4000, 0xd49a784bcd1b8afeULL),
                      make_floatx80(0x4000, 0xd49a784bcd1b8affULL));
}

void helper_fldl2e_ST0(CPUX86State *env)
{
    x87_push_constant(env, make_floatx80(0x3fff, 0xb8aa3b295c17f0bcULL),
                      make_floatx80(0x3fff, 0xb8aa3b295c17f0bbULL),
                      make_floatx80(0x3fff, 0xb8aa3b295c17f0bcULL));
}

void helper_fldpi_ST0(CPUX86State *env)
{
    x87_push_constant(env, make_floatx80(0x4000, 0xc90fdaa22168c235ULL),
                      make_floatx80(0x4000, 0xc90fdaa22168c234ULL),
                      make_floatx80(0x4000, 0xc90fdaa22168c235ULL));
}

void helper_fldlg2_ST0(CPUX86State *env)
{
    x87_push_constant(env, make_floatx80(0x3ffd, 0x9a209a84fbcff799ULL),
                      make_floatx80(0x3ffd, 0x9a209a84fbcff798ULL),
                      make_floatx80(0x3ffd, 0x9a209a84fbcff799ULL));
}

void helper_fldln2_ST0(CPUX86State *env)
{
    x87_push_constant(env, make_floatx80(0x3ffe, 0xb17217f7d1cf79acULL),
                      make_floatx80(0x3ffe, 0xb17217f7d1cf79abULL),
                      make_floatx80(0x3ffe, 0xb17217f7d1cf79acULL));
}

void helper_fldz_ST0(CPUX86State *env)
{
    floatx80 zero = make_floatx80(0x0000, 0x0000000000000000ULL);

    x87_push_constant(env, zero, zero, zero);
}

void helper_fldz_FT0(CPUX86State *env)
{
    //FT0 = floatx80_zero;
    floatx80 zero = { 0x0000000000000000LL, 0x0000 };
    FT0 = zero;
    env->ft0_denormal = false;
    env->ft0_empty = false;
}

uint32_t helper_fnstsw(CPUX86State *env)
{
    return (env->fpus & ~0x3800) | (env->fpstt & 0x7) << 11;
}

uint32_t helper_fnstcw(CPUX86State *env)
{
    return env->fpuc;
}

void update_fp_status(CPUX86State *env)
{
    int rnd_type;

    /* set rounding mode */
    switch (env->fpuc & FPU_RC_MASK) {
    default:
    case FPU_RC_NEAR:
        rnd_type = float_round_nearest_even;
        break;
    case FPU_RC_DOWN:
        rnd_type = float_round_down;
        break;
    case FPU_RC_UP:
        rnd_type = float_round_up;
        break;
    case FPU_RC_CHOP:
        rnd_type = float_round_to_zero;
        break;
    }
    set_float_rounding_mode(rnd_type, &env->fp_status);
    switch ((env->fpuc >> 8) & 3) {
    case 0:
        rnd_type = 32;
        break;
    case 2:
        rnd_type = 64;
        break;
    case 3:
    default:
        rnd_type = 80;
        break;
    }
    set_floatx80_rounding_precision(rnd_type, &env->fp_status);
}

/* Unmasking a flag already set in FSW sets ES and B; masking every set
 * flag clears them. */
void helper_fldcw(CPUX86State *env, uint32_t val)
{
    cpu_set_fpuc(env, val);
    env->fpus &= ~(FPUS_SE | FPUS_B);
    if (env->fpus & ~env->fpuc & 0x3f) {
        env->fpus |= FPUS_SE | FPUS_B;
    }
}

void helper_fclex(CPUX86State *env)
{
    env->fpus &= 0x7f00;
}

void helper_fwait(CPUX86State *env)
{
    if (env->fpus & FPUS_SE) {
        fpu_raise_exception(env, GETPC());
    }
}

static void do_fninit(CPUX86State *env)
{
    env->fpus = 0;
    env->fpstt = 0;
    env->fpcs = 0;
    env->fpds = 0;
    env->fpip = 0;
    env->fpdp = 0;
    env->fpop = 0;
    cpu_set_fpuc(env, 0x37f);
    env->fptags[0] = 1;
    env->fptags[1] = 1;
    env->fptags[2] = 1;
    env->fptags[3] = 1;
    env->fptags[4] = 1;
    env->fptags[5] = 1;
    env->fptags[6] = 1;
    env->fptags[7] = 1;
}

void helper_fninit(CPUX86State *env)
{
    do_fninit(env);
}

/* BCD ops */

void helper_fbld_ST0(CPUX86State *env, target_ulong ptr)
{
    floatx80 tmp;
    uint64_t val;
    unsigned int v;
    int i;

    /* The digits are read from the top, but a fault is on the first byte
     * that is not there, as on the processor. */
    if (!x86_probe_read(env, ptr, 10, GETPC())) {
        cpu_loop_exit_restore(env_cpu(env), GETPC());
    }
    val = 0;
    for (i = 8; i >= 0; i--) {
        v = cpu_ldub_data_ra(env, ptr + i, GETPC());
        val = (val * 100) + ((v >> 4) * 10) + (v & 0xf);
    }
    tmp = int64_to_floatx80(val, &env->fp_status);
    if (cpu_ldub_data_ra(env, ptr + 9, GETPC()) & 0x80) {
        tmp = floatx80_chs(tmp);
    }
    if (x87_push_ok(env)) {
        x87_push(env, tmp);
        env->fpus &= ~FPUS_C1;
    }
}

/*
 * FBSTP. A value whose rounded magnitude exceeds 18 digits raises IE and,
 * masked, stores the packed BCD indefinite, which has the bytes of the
 * floating-point QNaN indefinite.
 */
/* FBSTP writes nothing when its operand faults. As the E-cores do, it
 * checks the sign and top digits at ptr + 8 first; the P-cores write the
 * low eight bytes first. */
static void fbst_check(CPUX86State *env, target_ulong ptr, uintptr_t ra)
{
    if (!x86_probe_write(env, ptr + 8, 2, ra) ||
        !x86_probe_write(env, ptr, 8, ra)) {
        cpu_loop_exit_restore(env_cpu(env), ra);
    }
}

/*
 * FBSTP's check of its operand against the segment. A processor takes the
 * ten bytes of a result as one operand. The indefinite value it stores for
 * an operand it cannot convert, or for an empty register, it checks as
 * eight bytes and two, the two where the offset wraps to with the address
 * size, and then stores in one run all the same. Translated code has left
 * the operand's offset and segment in the CPU state.
 */
static void fbst_segment_check(CPUX86State *env, uint32_t operand, uint32_t ea,
                               bool result, uintptr_t ra)
{
    const int seg = (operand >> 8) & 7;
    const uint32_t mask = (operand & 0x10000) ? 0xffff : 0xffffffff;
    const X86SegBounds *bounds;

    if (!(operand & 1)) {
        return;
    }
    bounds = &env->seg_bounds[seg][(!(env->cr[0] & CR0_PE_MASK) ||
                                    (env->eflags & VM_MASK))
                                   ? X86_SEG_REAL : X86_SEG_WRITE];
    if (result ? !x86_seg_bounds_allow(bounds, ea, 10)
               : !x86_seg_bounds_allow(bounds, ea, 8) ||
                 !x86_seg_bounds_allow(bounds, (ea + 8) & mask, 2)) {
        raise_exception_err_ra(env, seg == R_SS ? EXCP0C_STACK : EXCP0D_GPF,
                               0, ra);
    }
}

void helper_fbst_ST0(CPUX86State *env, target_ulong ptr)
{
    const uint32_t operand = env->operand_seg;
    const uint32_t ea = env->operand_ea;
    int v;
    target_ulong mem_ref, mem_end;
    int64_t val;
    bool rounded_up, negative;

    env->operand_seg = 0;
    if (x87_empty(env, 0)) {
        /* the store first: when it faults the status word stays as it was */
        if (env->fpuc & FPUC_IM) {
            fbst_segment_check(env, operand, ea, false, GETPC());
            fbst_check(env, ptr, GETPC());
            helper_fstt(env, x87_indefinite(env), ptr, GETPC());
        }
        x87_stack_fault(env, false);
        return;
    }
    x87_begin(env);
    val = floatx80_to_int64(ST0, &env->fp_status);
    if ((get_float_exception_flags(&env->fp_status) & float_flag_invalid) ||
        val > INT64_C(999999999999999999) ||
        val < -INT64_C(999999999999999999)) {
        if (env->fpuc & FPUC_IM) {
            fbst_segment_check(env, operand, ea, false, GETPC());
            fbst_check(env, ptr, GETPC());
            helper_fstt(env, x87_indefinite(env), ptr, GETPC());
        }
        set_float_exception_flags(float_flag_invalid, &env->fp_status);
        x87_end(env, false, false);
        return;
    }
    rounded_up =
        x87_rounded_up(env, ST0, int64_to_floatx80(val, &env->fp_status));
    negative = floatx80_is_neg(ST0);
    fbst_segment_check(env, operand, ea, true, GETPC());
    fbst_check(env, ptr, GETPC());
    mem_ref = ptr;
    mem_end = mem_ref + 9;
    cpu_stb_data_ra(env, mem_end, negative ? 0x80 : 0x00, GETPC());
    if (val < 0) {
        val = -val;
    }
    while (mem_ref < mem_end) {
        if (val == 0) {
            break;
        }
        v = val % 100;
        val = val / 100;
        v = (int)((unsigned int)(v / 10) << 4) | (v % 10);
        cpu_stb_data_ra(env, mem_ref++, v, GETPC());
    }
    while (mem_ref < mem_end) {
        cpu_stb_data_ra(env, mem_ref++, 0, GETPC());
    }
    x87_end(env, false, rounded_up);
}





/*
 * The transcendental instructions. Each computes its result to about 120
 * bits (x87-transcendental.h) and rounds it once. The processor reports PE
 * for every result it computes, even an exact one, and the cases below
 * follow what it does with special and out-of-range operands, which the
 * SDM partly leaves undefined.
 */

/* The biased exponent below which FSIN, FCOS and FSINCOS return the
 * operand (or 1) unchanged, with C1 clear. */
#define X87T_TRIG_TINY_EXP (0x3fff - 68)

/*
 * How the processor's internal values differ from the exact ones, fitted
 * on 12,000 results from both core types of an Intel Core i9-13900H, with
 * the fits agreeing across both halves of the sample:
 *
 * - FYL2X multiplies y by log2(x) truncated to 67 significant bits, then
 *   rounds once. This reproduces the result and C1 of 99.6% of the
 *   results, against 86% for correct rounding. FYL2XP1 does the same with
 *   log2(1 + x) outside the range the SDM defines, and within it takes x
 *   times log2(1 + x) / x, each truncated to 67 bits (86%, against 74%).
 * - F2XM1 below 1/4 in magnitude takes e^y - 1 with y = x * ln 2, ln 2
 *   and the product each truncated to 67 bits, which reproduces all of
 *   its results below 1/8 and 93% up to 1/4. From 1/4 it rounds
 *   correctly on 95%. Together: 99%, against 81% for correct rounding.
 * - FYL2XP1 of x below 2^-65 in magnitude, denormal or not, is y times
 *   x * log2(e) truncated to 67 bits, with log2(e) rounded to 67 bits.
 * - FPATAN takes the arctangent of the smaller operand over the larger,
 *   truncated to 67 bits, and offsets it by multiples of pi / 2 from pi
 *   rounded to 66 bits, as the argument reduction of FSIN, FCOS, FSINCOS
 *   and FPTAN does (99%, against 95%). The arctangent of a ratio below
 *   2^-40 is the ratio.
 * - FPTAN divides the sine by the cosine, each truncated to 67 bits, and
 *   rounds the quotient (96%, against 89%).
 * - FSIN, FCOS and FSINCOS round correctly on 97% to 98% of results, and
 *   no simple model does better.
 */
/* The processor's intermediate results carry 67 significant bits. */
#define X87T_LOG_BITS 67
/* ln 2 truncated to 67 bits */
static const X87Wide x87t_ln2_67 = { 0xb17217f7d1cf79abULL,
                                     0xc000000000000000ULL, -1, false };

/* Truncates an unrounded value to its leading bits (64 to 128). */
static X87Wide x87t_trunc(X87Wide r, int bits)
{
    r.lo &= ~((1ULL << (128 - bits)) - 1);
    return r;
}

/* Rounds a computed result by FCW.RC with PE always reported, and UE for a
 * tiny result. Returns whether rounding increased the magnitude, and in
 * *exact whether the result needed no rounding. */
static floatx80 x87t_round_exact(CPUX86State *env, X87Wide r,
                                 bool *rounded_up, bool *exact)
{
    uint8_t flags = get_float_exception_flags(&env->fp_status);
    floatx80 f;

    *exact = true;
    if (x87w_is_zero(r)) {
        f = make_floatx80(r.neg ? 0x8000 : 0, 0);
        *rounded_up = false;
    } else {
        int rebias = 0;

        set_float_exception_flags(0, &env->fp_status);
        env->fp_status.floatx80_rounded_up = 0;
        f = roundAndPackFloatx80(80, r.neg, r.exp + 0x3fff, r.hi, r.lo,
                                 &env->fp_status);
        /* With OE or UE unmasked, a result that overflows or is tiny moves
         * into range by 3 * 2^13. */
        if (!(env->fpuc & FPUC_OM) && (f.high & 0x7fff) == 0x7fff) {
            rebias = -0x6000;
            flags |= float_flag_overflow;
        } else if (!(env->fpuc & FPUC_UM) && !(f.high & 0x7fff)) {
            rebias = 0x6000;
            flags |= float_flag_underflow;
        }
        if (rebias) {
            set_float_exception_flags(0, &env->fp_status);
            env->fp_status.floatx80_rounded_up = 0;
            f = roundAndPackFloatx80(80, r.neg, r.exp + rebias + 0x3fff, r.hi,
                                     r.lo, &env->fp_status);
        }
        *rounded_up = env->fp_status.floatx80_rounded_up;
        *exact = !(get_float_exception_flags(&env->fp_status) &
                   float_flag_inexact);
        set_float_exception_flags(
            flags | get_float_exception_flags(&env->fp_status),
            &env->fp_status);
    }
    float_raise(float_flag_inexact, &env->fp_status);
    if (!(f.high & 0x7fff) && f.low) {
        float_raise(float_flag_underflow, &env->fp_status);
    }
    return f;
}

static floatx80 x87t_round(CPUX86State *env, X87Wide r, bool *rounded_up)
{
    bool exact;

    return x87t_round_exact(env, r, rounded_up, &exact);
}

static inline floatx80 x87t_signed(floatx80 f, bool neg)
{
    return make_floatx80((f.high & 0x7fff) | (neg ? 0x8000 : 0), f.low);
}

static inline bool x87t_is_one(floatx80 a)
{
    return a.high == 0x3fff && a.low == (1ULL << 63);
}

/* A unary operation's NaN: quieted, with IE for a signaling NaN. */
static floatx80 x87t_nan(CPUX86State *env, floatx80 a)
{
    if (floatx80_is_signaling_nan(a, &env->fp_status)) {
        float_raise(float_flag_invalid, &env->fp_status);
        return floatx80_silence_nan(a, &env->fp_status);
    }
    return a;
}

static floatx80 x87t_invalid(CPUX86State *env)
{
    float_raise(float_flag_invalid, &env->fp_status);
    return floatx80_default_nan(&env->fp_status);
}

/* Whether a significand is an exact power of two once normalized. */
static inline bool x87t_power_of_two(X87Wide a)
{
    return a.hi == (1ULL << 63) && !a.lo;
}

/* y * log2(x) for finite nonzero y and finite positive x other than 1,
 * with log2(x) truncated as the processor does. When x is a power of two
 * the logarithm is exact; if the product needs no rounding the processor
 * still reports PE, with C1 set for x below 1. */
static floatx80 x87t_ylog2(CPUX86State *env, X87Wide y, X87Wide x,
                           bool *rounded_up)
{
    X87Wide l = x87w_log2(x);
    bool exact;
    floatx80 r;

    if (!x87t_power_of_two(x)) {
        l = x87t_trunc(l, X87T_LOG_BITS);
    }
    r = x87t_round_exact(env, x87w_mul(y, l), rounded_up, &exact);
    if (x87t_power_of_two(x) && exact) {
        *rounded_up = x.exp < 0;
    }
    return r;
}

X87_UNDOABLE_HELPER(f2xm1)
{
    floatx80 a = ST0;
    bool up = false;

    if (!x87_operands_ok(env, x87_empty(env, 0), 0)) {
        return;
    }
    x87_begin(env);
    if (floatx80_invalid_encoding(a)) {
        ST0 = x87t_invalid(env);
    } else if (floatx80_is_any_nan(a)) {
        ST0 = x87t_nan(env, a);
    } else if (floatx80_is_infinity(a)) {
        /* 2^+inf - 1 = +inf and 2^-inf - 1 = -1, both exact */
        ST0 = floatx80_is_neg(a) ? floatx80_chs(floatx80_one) : a;
    } else if (!floatx80_is_zero(a)) {
        int e = a.high & 0x7fff;

        if (e > 0x3fff || (e == 0x3fff && a.low != (1ULL << 63))) {
            /* Outside [-1, 1] the processor returns the operand. */
            float_raise(float_flag_inexact, &env->fp_status);
        } else if (e == 0x3fff) {
            ST0 = floatx80_is_neg(a) ? floatx80_chs(floatx80_half)
                                     : floatx80_one;
            float_raise(float_flag_inexact, &env->fp_status);
        } else {
            X87Wide x = x87w_from_floatx80(a), y;

            if (e < 0x3ffd) {
                /* below 1/4 in magnitude */
                y = x87t_trunc(x87w_mul(x, x87t_ln2_67), X87T_LOG_BITS);
            } else {
                y = x87w_mul(x, x87w_ln2);
            }
            ST0 = x87t_round(env, x87w_expm1(y), &up);
        }
    }
    x87_end(env, x87_denormal(a) && !floatx80_is_any_nan(a), up);
}

/* FYL2X and FYL2XP1 report DE for a denormal operand of either. */
static inline bool x87t_denormal2(floatx80 a, floatx80 b)
{
    return (x87_denormal(a) || x87_denormal(b)) && !floatx80_is_any_nan(a) &&
           !floatx80_is_any_nan(b);
}

X87_UNDOABLE_HELPER(fyl2x)
{
    floatx80 x = ST0, y = ST1, r;
    bool up = false;

    if (!x87_replace_st1_and_pop_ok(env)) {
        return;
    }
    x87_begin(env);
    if (floatx80_invalid_encoding(x) || floatx80_invalid_encoding(y)) {
        r = x87t_invalid(env);
    } else if (floatx80_is_any_nan(x) || floatx80_is_any_nan(y)) {
        r = floatx80_add(x, y, &env->fp_status);
    } else if (floatx80_is_neg(x) && !floatx80_is_zero(x)) {
        r = x87t_invalid(env);
    } else if (floatx80_is_zero(x)) {
        if (floatx80_is_zero(y)) {
            r = x87t_invalid(env);
        } else {
            if (!floatx80_is_infinity(y)) {
                float_raise(float_flag_divbyzero, &env->fp_status);
            }
            r = x87t_signed(floatx80_infinity, !floatx80_is_neg(y));
        }
    } else if (floatx80_is_infinity(x)) {
        r = floatx80_is_zero(y)
                ? x87t_invalid(env)
                : x87t_signed(floatx80_infinity, floatx80_is_neg(y));
    } else if (x87t_is_one(x)) {
        r = floatx80_is_infinity(y)
                ? x87t_invalid(env)
                : x87t_signed(floatx80_zero, floatx80_is_neg(y));
    } else if (floatx80_is_infinity(y) || floatx80_is_zero(y)) {
        /* log2(x) is negative for x below 1 */
        r = x87t_signed(floatx80_is_zero(y) ? floatx80_zero : floatx80_infinity,
                        floatx80_is_neg(y) != ((x.high & 0x7fff) < 0x3fff));
    } else {
        r = x87t_ylog2(env, x87w_from_floatx80(y), x87w_from_floatx80(x),
                       &up);
    }
    ST1 = r;
    fpop(env);
    x87_end(env, x87t_denormal2(x, y), up);
}

X87_UNDOABLE_HELPER(fyl2xp1)
{
    floatx80 x = ST0, y = ST1, r;
    bool up = false;
    bool neg = floatx80_is_neg(x) != floatx80_is_neg(y);

    if (!x87_replace_st1_and_pop_ok(env)) {
        return;
    }
    x87_begin(env);
    if (floatx80_invalid_encoding(x) || floatx80_invalid_encoding(y)) {
        r = x87t_invalid(env);
    } else if (floatx80_is_any_nan(x) || floatx80_is_any_nan(y)) {
        r = floatx80_add(x, y, &env->fp_status);
    } else if (floatx80_is_infinity(x)) {
        r = floatx80_is_neg(x) || floatx80_is_zero(y)
                ? x87t_invalid(env)
                : x87t_signed(floatx80_infinity, floatx80_is_neg(y));
    } else if (floatx80_is_zero(x)) {
        r = floatx80_is_infinity(y) ? x87t_invalid(env)
                                    : x87t_signed(floatx80_zero, neg);
    } else if (floatx80_is_infinity(y) || floatx80_is_zero(y)) {
        r = x87t_signed(floatx80_is_zero(y) ? floatx80_zero : floatx80_infinity,
                        neg);
    } else if (floatx80_is_neg(x) && (x.high & 0x7fff) >= 0x3fff) {
        /* For x <= -1 the processor returns x. */
        r = x;
        float_raise(float_flag_inexact, &env->fp_status);
    } else {
        X87Wide wx = x87w_from_floatx80(x), wy = x87w_from_floatx80(y);
        /* 1 - sqrt(2) / 2 * 2^64 */
        const uint64_t limit = 0x95f619980c4336f7ULL;
        int e = x.high & 0x7fff;

        if (e < 0x3fff - 65) {
            /* below 2^-65, and denormal: log2(e) rounded to 67 bits */
            X87Wide log2e = { 0xb8aa3b295c17f0bbULL, 0xc000000000000000ULL, 0,
                              false };

            r = x87t_round(env,
                           x87w_mul(wy, x87t_trunc(x87w_mul(wx, log2e),
                                                   X87T_LOG_BITS)),
                           &up);
        } else if (e < 0x3ffd || (e == 0x3ffd && x.low < limit)) {
            /* x * (log2(1 + x) / x), each factor truncated */
            X87Wide ratio = x87t_trunc(x87w_div(x87w_log2p1(wx), wx),
                                       X87T_LOG_BITS);

            r = x87t_round(env,
                           x87w_mul(wy, x87t_trunc(x87w_mul(wx, ratio),
                                                   X87T_LOG_BITS)),
                           &up);
        } else {
            X87Wide one = { 1ULL << 63, 0, 0, false };

            r = x87t_ylog2(env, wy, x87w_add(one, wx), &up);
        }
    }
    ST1 = r;
    fpop(env);
    x87_end(env, x87t_denormal2(x, y), up);
}

/* The processor's pi: 0xC90FDAA22168C234C * 2^-66. */
static const X87Wide x87t_p66 = { 0xc90fdaa22168c234ULL,
                                  0xc000000000000000ULL, 1, false };

/* A multiple k / 4 of the processor's pi, rounded, with the given sign. */
static floatx80 x87t_pi_quarters(CPUX86State *env, int k, bool neg,
                                 bool *rounded_up)
{
    X87Wide r = x87t_p66;

    if (k == 1) {
        r.exp -= 2;
    } else if (k == 2) {
        r.exp -= 1;
    } else if (k == 3) {
        X87Wide q = x87t_p66;

        q.exp -= 2;
        r = x87w_sub(r, q);
    }
    r.neg = neg;
    return x87t_round(env, r, rounded_up);
}

X87_UNDOABLE_HELPER(fpatan)
{
    floatx80 x = ST0, y = ST1, r;
    bool up = false, ny = floatx80_is_neg(y), nx = floatx80_is_neg(x);

    if (!x87_replace_st1_and_pop_ok(env)) {
        return;
    }
    x87_begin(env);
    if (floatx80_invalid_encoding(x) || floatx80_invalid_encoding(y)) {
        r = x87t_invalid(env);
    } else if (floatx80_is_any_nan(x) || floatx80_is_any_nan(y)) {
        r = floatx80_add(x, y, &env->fp_status);
    } else if (floatx80_is_zero(y)) {
        r = nx ? x87t_pi_quarters(env, 4, ny, &up) : y;
    } else if (floatx80_is_zero(x)) {
        r = x87t_pi_quarters(env, 2, ny, &up);
    } else if (floatx80_is_infinity(y)) {
        r = x87t_pi_quarters(env,
                             floatx80_is_infinity(x) ? (nx ? 3 : 1) : 2,
                             ny, &up);
    } else if (floatx80_is_infinity(x)) {
        r = nx ? x87t_pi_quarters(env, 4, ny, &up)
               : x87t_signed(floatx80_zero, ny);
    } else {
        r = x87t_round(env,
                       x87w_atan2(x87w_from_floatx80(y), x87w_from_floatx80(x),
                                  x87t_p66),
                       &up);
    }
    ST1 = r;
    fpop(env);
    x87_end(env, x87t_denormal2(x, y), up);
}

/* The common operand cases of FSIN, FCOS, FSINCOS and FPTAN. Returns
 * X87T_COMPUTE when the caller must compute from x, or another outcome:
 * a NaN result in *nan, an invalid operand, an out-of-range operand left
 * in place with C2 set, or zero. */
enum { X87T_COMPUTE, X87T_NAN, X87T_RANGE, X87T_ZERO, X87T_TINY };

static int x87t_trig_operand(CPUX86State *env, floatx80 a, floatx80 *nan)
{
    int e = a.high & 0x7fff;

    env->fpus &= ~FPUS_C2;
    if (floatx80_invalid_encoding(a) || floatx80_is_infinity(a)) {
        *nan = x87t_invalid(env);
        return X87T_NAN;
    }
    if (floatx80_is_any_nan(a)) {
        *nan = x87t_nan(env, a);
        return X87T_NAN;
    }
    if (e >= 0x3fff + 63) {
        env->fpus |= FPUS_C2;
        return X87T_RANGE;
    }
    if (floatx80_is_zero(a)) {
        return X87T_ZERO;
    }
    if (e < X87T_TRIG_TINY_EXP) {
        return X87T_TINY;
    }
    return X87T_COMPUTE;
}

/* sin or cos of x through the processor's reduction: the sine or cosine of
 * the reduced argument, chosen and signed by the quadrant. */
static X87Wide x87t_trig(floatx80 a, bool cosine)
{
    X87Wide x = x87w_from_floatx80(a), r, v;
    bool neg = x.neg;
    int q;

    x.neg = false;
    q = x87w_reduce(x, &r);
    if (cosine) {
        q++;
        neg = false;
    }
    v = (q & 1) ? x87w_cos_reduced(r) : x87w_sin_reduced(r);
    if (q & 2) {
        v = x87w_neg(v);
    }
    if (neg) {
        v = x87w_neg(v);
    }
    return v;
}

/* Both, through one reduction. */
static void x87t_sincos(floatx80 a, X87Wide *sn, X87Wide *cs)
{
    X87Wide x = x87w_from_floatx80(a), r, s, c;
    bool neg = x.neg;
    int q;

    x.neg = false;
    q = x87w_reduce(x, &r);
    x87w_sincos_reduced(r, &s, &c);
    *sn = (q & 1) ? c : s;
    if (q & 2) {
        *sn = x87w_neg(*sn);
    }
    if (neg) {
        *sn = x87w_neg(*sn);
    }
    q++;
    *cs = (q & 1) ? c : s;
    if (q & 2) {
        *cs = x87w_neg(*cs);
    }
}

X87_UNDOABLE_HELPER(fsin)
{
    floatx80 a = ST0, nan;
    bool up = false;

    if (!x87_operands_ok(env, x87_empty(env, 0), 0)) {
        env->fpus &= ~FPUS_C2;
        return;
    }
    x87_begin(env);
    switch (x87t_trig_operand(env, a, &nan)) {
    case X87T_NAN:
        ST0 = nan;
        break;
    case X87T_TINY:
        ST0 = x87t_round(env, x87w_from_floatx80(a), &up);
        up = false;
        break;
    case X87T_COMPUTE:
        ST0 = x87t_round(env, x87t_trig(a, false), &up);
        break;
    }
    x87_end(env, x87_denormal(a) && !floatx80_is_any_nan(a), up);
}

X87_UNDOABLE_HELPER(fcos)
{
    floatx80 a = ST0, nan;
    bool up = false;

    if (!x87_operands_ok(env, x87_empty(env, 0), 0)) {
        env->fpus &= ~FPUS_C2;
        return;
    }
    x87_begin(env);
    switch (x87t_trig_operand(env, a, &nan)) {
    case X87T_NAN:
        ST0 = nan;
        break;
    case X87T_ZERO:
        ST0 = floatx80_one;
        break;
    case X87T_TINY:
        ST0 = floatx80_one;
        float_raise(float_flag_inexact, &env->fp_status);
        break;
    case X87T_COMPUTE:
        ST0 = x87t_round(env, x87t_trig(a, true), &up);
        break;
    }
    x87_end(env, x87_denormal(a) && !floatx80_is_any_nan(a), up);
}

/* FSINCOS leaves the cosine in ST0 and the sine in ST1; C1 reports the
 * cosine's rounding. */
X87_UNDOABLE_HELPER(fsincos)
{
    floatx80 a = ST0, nan, sn = a, cs = a;
    bool up = false, sup;

    /* A stack fault reports the operand in range: C2 clear. */
    if (!x87_replace_and_push_ok(env)) {
        env->fpus &= ~FPUS_C2;
        return;
    }
    x87_begin(env);
    switch (x87t_trig_operand(env, a, &nan)) {
    case X87T_RANGE:
        x87_end(env, false, false);
        return;
    case X87T_NAN:
        sn = cs = nan;
        break;
    case X87T_ZERO:
        cs = floatx80_one;
        break;
    case X87T_TINY:
        sn = x87t_round(env, x87w_from_floatx80(a), &sup);
        cs = floatx80_one;
        break;
    default: {
        X87Wide s, c;

        x87t_sincos(a, &s, &c);
        sn = x87t_round(env, s, &sup);
        cs = x87t_round(env, c, &up);
        break;
    }
    }
    ST0 = sn;
    x87_push(env, cs);
    x87_end(env, x87_denormal(a) && !floatx80_is_any_nan(a), up);
}

/* FPTAN leaves 1 in ST0 and the tangent in ST1. */
X87_UNDOABLE_HELPER(fptan)
{
    floatx80 a = ST0, nan, t = a, one = floatx80_one;
    bool up = false;

    if (!x87_replace_and_push_ok(env)) {
        env->fpus &= ~FPUS_C2;
        return;
    }
    x87_begin(env);
    switch (x87t_trig_operand(env, a, &nan)) {
    case X87T_RANGE:
        x87_end(env, false, false);
        return;
    case X87T_NAN:
        t = one = nan;
        break;
    case X87T_ZERO:
        break;
    case X87T_TINY:
        t = x87t_round(env, x87w_from_floatx80(a), &up);
        up = false;
        break;
    default: {
        X87Wide s, c;

        /* The quotient of the sine and cosine truncated to 67 bits */
        x87t_sincos(a, &s, &c);
        t = x87t_round(env,
                       x87w_div_rounded(x87t_trunc(s, X87T_LOG_BITS),
                                        x87t_trunc(c, X87T_LOG_BITS)),
                       &up);
        break;
    }
    }
    ST0 = t;
    x87_push(env, one);
    x87_end(env, x87_denormal(a) && !floatx80_is_any_nan(a), up);
}

X87_UNDOABLE_HELPER(fxtract)
{
    CPU_LDoubleU temp;
    bool denormal = false;

    if (!x87_replace_and_push_ok(env)) {
        return;
    }
    x87_begin(env);
    temp.d = ST0;

    if (floatx80_is_zero(ST0)) {
        /* Easy way to generate -inf and raising division by 0 exception */
        floatx80 zero = { 0x0000000000000000LL, 0x0000 };
        floatx80 one  = { 0x8000000000000000LL, 0x3fff };
        ST0 = floatx80_div(floatx80_chs(one), zero,
                           &env->fp_status);
        fpush(env);
        ST0 = temp.d;
    } else if (floatx80_invalid_encoding(ST0)) {
        float_raise(float_flag_invalid, &env->fp_status);
        ST0 = floatx80_default_nan(&env->fp_status);
        fpush(env);
        ST0 = ST1;
    } else if (floatx80_is_any_nan(ST0)) {
        ST0 = floatx80_add(ST0, ST0, &env->fp_status);
        fpush(env);
        ST0 = ST1;
    } else if (floatx80_is_infinity(ST0)) {
        fpush(env);
        ST0 = ST1;
        ST1 = floatx80_infinity;
    } else {
        int expdif;

        if (EXPD(temp) == 0) {
            /* A denormal's significand is normalized and DE reported. */
            int shift = clz64(temp.l.lower);

            temp.l.lower <<= shift;
            expdif = 1 - EXPBIAS - shift;
            denormal = true;
        } else {
            expdif = EXPD(temp) - EXPBIAS;
        }
        /* DP exponent bias */
        ST0 = int32_to_floatx80(expdif, &env->fp_status);
        fpush(env);
        BIASEXPONENT(temp);
        ST0 = temp.d;
    }
    x87_end(env, denormal, false);
}

/*
 * FPREM and FPREM1. The remainder is exact whatever FCW.PC selects. When
 * the exponents differ by 64 or more, one step reduces the difference D by
 * a multiple of 32: it divides by ST1 scaled by 2^(D - N) with
 * N = 32 + D % 32, truncating the quotient, and sets C2 to ask for another.
 */
/* An unmasked IE or DE stops FPREM and FPREM1 before their result: ST0
 * keeps its value, and C2 and C1 are cleared while C3 and C0 are kept, as
 * for a stack fault. */
static bool fprem_cancelled(CPUX86State *env, floatx80 old)
{
    if (!env->fpu_cancel) {
        return false;
    }
    ST0 = old;
    env->fpus &= ~(FPUS_C2 | FPUS_C1);
    return true;
}

static void helper_fprem_common(CPUX86State *env, bool mod)
{
    uint64_t quotient;
    CPU_LDoubleU temp0, temp1;
    int exp0, exp1, expdiff, saved_precision;
    bool denormal;
    floatx80 old;

    /* A stack fault clears C2 and C1 and keeps C3 and C0. */
    if (x87_empty(env, 0) || x87_empty(env, 1)) {
        env->fpus &= ~FPUS_C2;
        x87_operands_ok(env, true, 0);
        return;
    }
    x87_begin(env);
    old = ST0;
    denormal = x87_denormal_operands(ST0, ST1);
    saved_precision = get_floatx80_rounding_precision(&env->fp_status);
    set_floatx80_rounding_precision(80, &env->fp_status);

    temp0.d = ST0;
    temp1.d = ST1;
    exp0 = EXPD(temp0);
    exp1 = EXPD(temp1);

    if (floatx80_is_zero(ST0) || floatx80_is_zero(ST1) ||
        exp0 == MAXEXPD || exp1 == MAXEXPD ||
        floatx80_invalid_encoding(ST0) ||
        floatx80_invalid_encoding(ST1)) {
        ST0 = floatx80_modrem(ST0, ST1, mod, &quotient, &env->fp_status);
        set_floatx80_rounding_precision(saved_precision, &env->fp_status);
        x87_end(env, denormal, false);
        if (fprem_cancelled(env, old)) {
            return;
        }
        /* A NaN result keeps C3 and C0; an exact one has quotient 0. */
        env->fpus &= floatx80_is_any_nan(ST0) ? ~(FPUS_C2 | FPUS_C1) : ~0x4700;
        return;
    }

    if (exp0 == 0) {
        exp0 = 1 - clz64(temp0.l.lower);
    }
    if (exp1 == 0) {
        exp1 = 1 - clz64(temp1.l.lower);
    }
    expdiff = exp0 - exp1;

    if (expdiff < 64) {
        ST0 = x87_rebias_tiny(
            env, floatx80_modrem(ST0, ST1, mod, &quotient, &env->fp_status));
        set_floatx80_rounding_precision(saved_precision, &env->fp_status);
        x87_end(env, denormal, false);
        if (fprem_cancelled(env, old)) {
            return;
        }
        env->fpus &= ~0x4700; /* (C3,C2,C1,C0) <-- 0000 */
        /* (C0,C3,C1) <-- (q2,q1,q0) */
        env->fpus |= (quotient & 0x4) << (8 - 2);
        env->fpus |= (quotient & 0x2) << (14 - 1);
        env->fpus |= (quotient & 0x1) << (9 - 0);
    } else {
        const int n = 32 + (expdiff & 31);

        temp1.d = floatx80_scalbn(temp1.d, expdiff - n,
                                  &env->fp_status);
        ST0 = floatx80_modrem(ST0, temp1.d, true, &quotient,
                             &env->fp_status);
        set_floatx80_rounding_precision(saved_precision, &env->fp_status);
        x87_end(env, denormal, false);
        if (fprem_cancelled(env, old)) {
            return;
        }
        env->fpus &= ~0x4700; /* (C3,C2,C1,C0) <-- 0000 */
        env->fpus |= 0x400; /* C2 <-- 1 */
    }
}

X87_UNDOABLE_HELPER(fprem1)
{
    helper_fprem_common(env, false);
}

X87_UNDOABLE_HELPER(fprem)
{
    helper_fprem_common(env, true);
}


X87_UNDOABLE_HELPER(fsqrt)
{
    floatx80 a = ST0;

    if (!x87_operands_ok(env, x87_empty(env, 0), 0)) {
        return;
    }
    x87_begin(env);
    ST0 = floatx80_sqrt(a, &env->fp_status);
    x87_end(env, x87_denormal_operands(a, a),
            env->fp_status.floatx80_rounded_up);
}


X87_UNDOABLE_HELPER(frndint)
{
    floatx80 a = ST0;

    if (!x87_operands_ok(env, x87_empty(env, 0), 0)) {
        return;
    }
    x87_begin(env);
    ST0 = floatx80_round_to_int(a, &env->fp_status);
    x87_end(env, x87_denormal_operands(a, a),
            x87_rounded_up(env, a, ST0));
}

X87_UNDOABLE_HELPER(fscale)
{
    floatx80 a = ST0, b = ST1;
    bool rounded_up = false;

    if (!x87_operands_ok(env, x87_empty(env, 0) || x87_empty(env, 1), 0)) {
        return;
    }
    x87_begin(env);
    if (floatx80_invalid_encoding(a) || floatx80_invalid_encoding(b)) {
        float_raise(float_flag_invalid, &env->fp_status);
        ST0 = floatx80_default_nan(&env->fp_status);
    } else if (floatx80_is_any_nan(a) || floatx80_is_any_nan(b)) {
        ST0 = floatx80_add(a, b, &env->fp_status);
    } else if (floatx80_is_infinity(b)) {
        bool shrink = floatx80_is_neg(b);

        if (shrink ? floatx80_is_infinity(a) : floatx80_is_zero(a)) {
            float_raise(float_flag_invalid, &env->fp_status);
            ST0 = floatx80_default_nan(&env->fp_status);
        } else if (floatx80_is_zero(a) || floatx80_is_infinity(a)) {
            ST0 = a;
        } else {
            floatx80 r = shrink ? floatx80_zero : floatx80_infinity;

            ST0 = floatx80_is_neg(a) ? floatx80_chs(r) : r;
        }
    } else {
        /* The scale is ST1 truncated; its conversion raises nothing. */
        uint8_t flags = get_float_exception_flags(&env->fp_status);
        int n = floatx80_to_int32_round_to_zero(b, &env->fp_status);
        int saved_precision =
            get_floatx80_rounding_precision(&env->fp_status);

        floatx80 r;

        set_float_exception_flags(flags, &env->fp_status);
        set_floatx80_rounding_precision(80, &env->fp_status);
        r = floatx80_scalbn(a, n, &env->fp_status);
        flags = get_float_exception_flags(&env->fp_status);
        /* With OE or UE unmasked, the result moves into range by 3 * 2^13 */
        if (!(env->fpuc & FPUC_OM) && (flags & float_flag_overflow)) {
            set_float_exception_flags(0, &env->fp_status);
            r = floatx80_scalbn(a, n - 0x6000, &env->fp_status);
            float_raise(float_flag_overflow, &env->fp_status);
        } else if (!(env->fpuc & FPUC_UM) &&
                   ((flags & float_flag_underflow) ||
                    (!(r.high & 0x7fff) && r.low))) {
            set_float_exception_flags(0, &env->fp_status);
            r = floatx80_scalbn(a, n + 0x6000, &env->fp_status);
            float_raise(float_flag_underflow, &env->fp_status);
        }
        ST0 = r;
        set_floatx80_rounding_precision(saved_precision, &env->fp_status);
        rounded_up = env->fp_status.floatx80_rounded_up;
    }
    x87_end(env, x87_denormal_operands(a, b), rounded_up);
}



void helper_fxam_ST0(CPUX86State *env)
{
    CPU_LDoubleU temp;
    int expdif;

    temp.d = ST0;

    env->fpus &= ~0x4700; /* (C3,C2,C1,C0) <-- 0000 */
    if (SIGND(temp)) {
        env->fpus |= 0x200; /* C1 <-- 1 */
    }

    if (env->fptags[env->fpstt]) {
        env->fpus |= 0x4100; /* Empty */
        return;
    }

    /* With a nonzero exponent and the integer bit clear, the encoding is
     * unsupported: C3, C2 and C0 clear. A pseudo-denormal is a denormal. */
    expdif = EXPD(temp);
    if (expdif != 0 && !(MANTD(temp) >> 63)) {
        return;
    } else if (expdif == MAXEXPD) {
        if (MANTD(temp) == 0x8000000000000000ULL) {
            env->fpus |= 0x500; /* Infinity */
        } else {
            env->fpus |= 0x100; /* NaN */
        }
    } else if (expdif == 0) {
        if (MANTD(temp) == 0) {
            env->fpus |=  0x4000; /* Zero */
        } else {
            env->fpus |= 0x4400; /* Denormal */
        }
    } else {
        env->fpus |= 0x400;
    }
}

/* FCS and FDS, which processors that deprecate them save as zero. */
static uint16_t x87_code_selector(CPUX86State *env)
{
    return env->features[FEAT_7_0_EBX] & CPUID_7_0_EBX_ZERO_FCS_FDS
               ? 0 : env->fpcs;
}

static uint16_t x87_data_selector(CPUX86State *env)
{
    return env->features[FEAT_7_0_EBX] & CPUID_7_0_EBX_ZERO_FCS_FDS
               ? 0 : env->fpds;
}

/* FNSTENV, FNSAVE, FLDENV and FRSTOR use the real-address mode image in
 * real-address and virtual-8086 mode. */
static bool x87_real_mode_image(CPUX86State *env)
{
    return !(env->cr[0] & CR0_PE_MASK) || (env->eflags & VM_MASK);
}

/* A pointer of that image: the linear address, which processors that
 * deprecate FCS and FDS keep, and which a selector and an offset give on
 * the others. */
static uint32_t x87_linear_pointer(CPUX86State *env, uint16_t selector,
                                   target_ulong pointer)
{
    return env->features[FEAT_7_0_EBX] & CPUID_7_0_EBX_ZERO_FCS_FDS
               ? (uint32_t)pointer
               : ((uint32_t)selector << 4) + (uint32_t)pointer;
}

/* The seven words or doublewords of the environment FNSTENV and FNSAVE store. */
static void x87_environment_fields(CPUX86State *env, int data32,
                                   uint32_t field[7])
{
    int fpus, fptag, exp, i;
    uint64_t mant;
    CPU_LDoubleU tmp;

    fpus = (env->fpus & ~0x3800) | (env->fpstt & 0x7) << 11;
    fptag = 0;
    for (i = 7; i >= 0; i--) {
        fptag <<= 2;
        if (env->fptags[i]) {
            fptag |= 3;
        } else {
            tmp.d = env->fpregs[i].d;
            exp = EXPD(tmp);
            mant = MANTD(tmp);
            if (exp == 0 && mant == 0) {
                /* zero */
                fptag |= 1;
            } else if (exp == 0 || exp == MAXEXPD
                       || (mant & (1ULL << 63)) == 0) {
                /* NaNs, infinity, denormal */
                fptag |= 2;
            }
        }
    }

    if (x87_real_mode_image(env)) {
        /* Real-address and virtual-8086 mode: the pointers are linear
         * addresses with no selectors, their upper bits from bit 12 of the
         * word or doubleword after the low 16, and the last opcode shares
         * the instruction pointer's. */
        const uint32_t fip = x87_linear_pointer(env, env->fpcs, env->fpip);
        const uint32_t fdp = x87_linear_pointer(env, env->fpds, env->fpdp);
        const uint32_t fop = env->fpop & 0x7ff;

        if (data32) {
            field[0] = 0xffff0000 | env->fpuc;
            field[1] = 0xffff0000 | fpus;
            field[2] = 0xffff0000 | fptag;
            field[3] = 0xffff0000 | (fip & 0xffff);
            field[4] = (fip >> 16) << 12 | fop;
            field[5] = 0xffff0000 | (fdp & 0xffff);
            field[6] = (fdp >> 16) << 12;
        } else {
            field[0] = env->fpuc;
            field[1] = fpus;
            field[2] = fptag;
            field[3] = fip & 0xffff;
            field[4] = ((fip >> 16) & 0xf) << 12 | fop;
            field[5] = fdp & 0xffff;
            field[6] = ((fdp >> 16) & 0xf) << 12;
        }
    } else if (data32) {
        /* 32 bit; the reserved upper halves of the control, status, tag
         * and data selector words are stored as ones, and the last opcode
         * shares the code selector's doubleword. */
        field[0] = 0xffff0000 | env->fpuc;
        field[1] = 0xffff0000 | fpus;
        field[2] = 0xffff0000 | fptag;
        field[3] = env->fpip;
        field[4] = x87_code_selector(env) | (env->fpop & 0x7ff) << 16;
        field[5] = env->fpdp;
        field[6] = 0xffff0000 | x87_data_selector(env);
    } else {
        /* 16 bit */
        field[0] = env->fpuc;
        field[1] = fpus;
        field[2] = fptag;
        field[3] = env->fpip;
        field[4] = x87_code_selector(env);
        field[5] = env->fpdp;
        field[6] = x87_data_selector(env);
    }
}

/*
 * FNSTENV, FNSAVE, FLDENV and FRSTOR address their image in parts: seven
 * words or doublewords, then for the two larger ones eight registers of ten
 * bytes. Through a segment with bounds each part is checked where it lies: an
 * image that runs over 64 KiB through 16-bit addresses goes on at offset 0,
 * and faults only when one of its parts lies across the limit.
 */

/* The parts of an image: seven words or doublewords, then the registers. */
static unsigned x87_image_part_offset(int data32, int part, unsigned *size)
{
    const unsigned unit = 2 << data32;

    if (part < 7) {
        *size = unit;
        return part * unit;
    }
    *size = 10;
    return 7 * unit + (part - 7) * 10;
}

/* The segment has to allow a part, then its page. */
static void x87_image_check_part(CPUX86State *env, const X86Operand *image,
                                 unsigned offset, unsigned size, bool write,
                                 uintptr_t ra)
{
    if (!x86_operand_allowed(env, image, offset, size, write)) {
        x86_operand_fault(env, image, ra);
    }
    if (!(write ? x86_probe_write : x86_probe_read)(
            env, x86_operand_part(env, image, offset), size, ra)) {
        cpu_loop_exit_restore(env_cpu(env), ra);
    }
}

/*
 * Before a store or a load part by part. The first part is tried and then the
 * last byte of the image, so that one that runs past the limit stores nothing;
 * one that wraps to the start of the segment ends within it. The memory of
 * every part the instruction will reach follows, so that a page fault leaves
 * nothing stored. A part that lies across the limit is another matter: a
 * processor finds it only when it gets there, with the parts in front of
 * it stored, so for a store the trying stops at that part and the store
 * raises the fault when it arrives. A load has nothing to undo and faults
 * here.
 */
static void x87_image_check_parts(CPUX86State *env, const X86Operand *image,
                                  int data32, bool registers, bool write,
                                  uintptr_t ra)
{
    const int parts = registers ? 15 : 7;
    unsigned size;
    unsigned offset = x87_image_part_offset(data32, parts - 1, &size);
    int i;

    x87_image_check_part(env, image, 0, 2 << data32, write, ra);
    x87_image_check_part(env, image, offset + size - 1, 1, write, ra);
    for (i = 1; i < parts; i++) {
        offset = x87_image_part_offset(data32, i, &size);
        if (write && !x86_operand_allowed(env, image, offset, size, true)) {
            return;
        }
        x87_image_check_part(env, image, offset, size, write, ra);
    }
}

/* Where a part of a store goes: the fault of a part across the limit comes
 * here, after the parts in front of it. */
static target_ulong x87_image_store_part(CPUX86State *env,
                                         const X86Operand *image, int data32,
                                         int part, uintptr_t ra)
{
    unsigned size;
    const unsigned offset = x87_image_part_offset(data32, part, &size);

    if (image->seg >= 0 &&
        !x86_operand_allowed(env, image, offset, size, true)) {
        x86_operand_fault(env, image, ra);
    }
    return x86_operand_part(env, image, offset);
}

static void do_fstenv(CPUX86State *env, const X86Operand *image, int data32,
                      uintptr_t retaddr)
{
    uint32_t field[7];
    int i;

    x87_environment_fields(env, data32, field);
    for (i = 0; i < 7; i++) {
        const target_ulong at = x87_image_store_part(env, image, data32, i,
                                                     retaddr);

        if (data32) {
            cpu_stl_data_ra(env, at, field[i], retaddr);
        } else {
            cpu_stw_data_ra(env, at, field[i], retaddr);
        }
    }
}

typedef bool X86AreaProbe(CPUArchState *env, abi_ptr ptr, size_t size,
                          uintptr_t retaddr);

/*
 * The x87, FXSAVE and XSAVE state saves and restores write or load nothing
 * when any byte of their area faults: they check it all first. When both
 * ends would fault, FNSTENV, FNSAVE, FLDENV and FRSTOR report the first
 * byte and FXSAVE and FXRSTOR the last, as the processor does.
 */
static void check_state_area(CPUX86State *env, target_ulong ptr, size_t size,
                             size_t first_size, bool write, bool last_first,
                             uintptr_t ra)
{
    X86AreaProbe *probe = write ? x86_probe_write : x86_probe_read;
    target_ulong last = ptr + size - 1;

    if (last_first ? !probe(env, last, 1, ra) ||
                         !probe(env, ptr, first_size, ra)
                   : !probe(env, ptr, first_size, ra) ||
                         !probe(env, last, 1, ra)) {
        cpu_loop_exit_restore(env_cpu(env), ra);
    }
    if (!probe(env, ptr, size, ra)) {
        cpu_loop_exit_restore(env_cpu(env), ra);
    }
}

void helper_fstenv(CPUX86State *env, target_ulong ptr, int data32)
{
    const X86Operand image = x86_operand(env, ptr);

    if (image.seg >= 0) {
        x87_image_check_parts(env, &image, data32, false, true, GETPC());
    } else {
        check_state_area(env, ptr, 14 << data32, 2 << data32, true, false,
                         GETPC());
    }
    do_fstenv(env, &image, data32, GETPC());
    /* Then it masks every exception, which clears ES and B. */
    cpu_set_fpuc(env, env->fpuc | 0x3f);
}

/* Loads a status word: the error summary and busy bits are not stored
 * but follow from the exception flags the control word leaves unmasked. */
static void cpu_set_fpus(CPUX86State *env, uint16_t fpus)
{
    env->fpstt = (fpus >> 11) & 7;
    env->fpus = fpus & ~0x3800 & ~FPUS_B & ~FPUS_SE;
    if (fpus & ~env->fpuc & 0x3f) {
        env->fpus |= FPUS_SE | FPUS_B;
    }
    if (!(env->fpus & FPUS_SE)) {
        /*
         * Here the processor deasserts FERR#; in response, the chipset deasserts
         * IGNNE#.
         */
        cpu_clear_ignne(env);
    }
}

/* The 14- or 28-byte environment image FNSTENV stores, read whole before
 * any of it is loaded, so that a fault on a later field leaves the x87
 * state as it was, as on the processor. */
typedef struct X87Environment {
    uint32_t field[7];
} X87Environment;

static void read_x87_environment(CPUX86State *env, const X86Operand *at,
                                 int data32, X87Environment *image,
                                 uintptr_t retaddr)
{
    for (int i = 0; i < 7; i++) {
        image->field[i] =
            data32 ? cpu_ldl_data_ra(env, x86_operand_part(env, at, 4 * i),
                                     retaddr)
                   : cpu_lduw_data_ra(env, x86_operand_part(env, at, 2 * i),
                                      retaddr);
    }
}

static void load_x87_environment(CPUX86State *env, int data32,
                                 const X87Environment *image)
{
    int i, fptag = image->field[2];

    cpu_set_fpuc(env, image->field[0] & 0xffff);
    cpu_set_fpus(env, image->field[1] & 0xffff);
    for (i = 0; i < 8; i++) {
        env->fptags[i] = ((fptag & 3) == 3);
        fptag >>= 2;
    }
    if (x87_real_mode_image(env)) {
        /* Linear pointers, kept as offsets from selectors of 0, and the
         * opcode in both sizes. */
        const uint32_t high = data32 ? 0xffff : 0xf;

        env->fpip = (image->field[3] & 0xffff) |
                    ((image->field[4] >> 12) & high) << 16;
        env->fpcs = 0;
        env->fpop = image->field[4] & 0x7ff;
        env->fpdp = (image->field[5] & 0xffff) |
                    ((image->field[6] >> 12) & high) << 16;
        env->fpds = 0;
        return;
    }
    /* The pointers and the last opcode FNSTENV stored come back too; the
     * 16-bit format has no opcode. */
    env->fpip = image->field[3];
    env->fpcs = image->field[4] & 0xffff;
    if (data32) {
        env->fpop = (image->field[4] >> 16) & 0x7ff;
    }
    env->fpdp = image->field[5];
    env->fpds = image->field[6] & 0xffff;
}

static void do_fldenv(CPUX86State *env, const X86Operand *at, int data32,
                      uintptr_t retaddr)
{
    X87Environment image;

    read_x87_environment(env, at, data32, &image, retaddr);
    load_x87_environment(env, data32, &image);
}

void helper_fldenv(CPUX86State *env, target_ulong ptr, int data32)
{
    const X86Operand at = x86_operand(env, ptr);

    if (at.seg >= 0) {
        x87_image_check_parts(env, &at, data32, false, false, GETPC());
    } else {
        check_state_area(env, ptr, 14 << data32, 2 << data32, false, false,
                         GETPC());
    }
    do_fldenv(env, &at, data32, GETPC());
}

void helper_fsave(CPUX86State *env, target_ulong ptr, int data32)
{
    const X86Operand image = x86_operand(env, ptr);
    floatx80 tmp;
    int i;

    if (image.seg >= 0) {
        x87_image_check_parts(env, &image, data32, true, true, GETPC());
    } else {
        check_state_area(env, ptr, (14 << data32) + 80, 2 << data32, true,
                         false, GETPC());
    }
    do_fstenv(env, &image, data32, GETPC());

    for (i = 0; i < 8; i++) {
        tmp = ST(i);
        helper_fstt(env, tmp,
                    x87_image_store_part(env, &image, data32, 7 + i, GETPC()),
                    GETPC());
    }

    do_fninit(env);
}

void helper_frstor(CPUX86State *env, target_ulong ptr, int data32)
{
    const X86Operand at = x86_operand(env, ptr);
    X87Environment image;
    floatx80 regs[8];
    int i;

    /* Everything is read before anything is loaded. */
    if (at.seg >= 0) {
        x87_image_check_parts(env, &at, data32, true, false, GETPC());
    } else {
        check_state_area(env, ptr, (14 << data32) + 80, 2 << data32, false,
                         false, GETPC());
    }
    read_x87_environment(env, &at, data32, &image, GETPC());
    for (i = 0; i < 8; i++) {
        regs[i] = helper_fldt(
            env, x86_operand_part(env, &at, (14 << data32) + 10 * i), GETPC());
    }
    load_x87_environment(env, data32, &image);
    for (i = 0; i < 8; i++) {
        ST(i) = regs[i];
    }
}

#define XO(X)  offsetof(X86XSaveArea, X)

/* The areas of FXSAVE and XSAVE are addressed in parts as an x87 image is:
 * every field of the legacy area lies within one of its 16-byte cells, and the
 * offset of each cell wraps with the address size. The components behind it
 * follow a register or eight bytes at a time. */
#define LEGACY(area, field) x86_operand_part(env, area, XO(legacy.field))

static void do_xsave_fpu(CPUX86State *env, const X86Operand *area, uintptr_t ra)
{
    int fpus, fptag, i;
    target_ulong addr;

    fpus = (env->fpus & ~0x3800) | (env->fpstt & 0x7) << 11;
    fptag = 0;
    for (i = 0; i < 8; i++) {
        fptag |= (env->fptags[i] << i);
    }

    cpu_stw_data_ra(env, LEGACY(area, fcw), env->fpuc, ra);
    cpu_stw_data_ra(env, LEGACY(area, fsw), fpus, ra);
    cpu_stw_data_ra(env, LEGACY(area, ftw), fptag ^ 0xff, ra);
    cpu_stw_data_ra(env, LEGACY(area, fpop), env->fpop, ra);

    /* The last instruction and data pointers, in their 64-bit form. */
    cpu_stq_data_ra(env, LEGACY(area, fpip), env->fpip, ra); /* eip+sel; rip */
    cpu_stq_data_ra(env, LEGACY(area, fpdp), env->fpdp, ra); /* edp+sel; rdp */

    for (i = 0; i < 8; i++) {
        floatx80 tmp = ST(i);

        addr = x86_operand_part(env, area, XO(legacy.fpregs) + 16 * i);
        helper_fstt(env, tmp, addr, ra);
        cpu_stl_data_ra(env, addr + 10, 0, ra);
        cpu_stw_data_ra(env, addr + 14, 0, ra);
    }
}

static void do_xsave_mxcsr(CPUX86State *env, const X86Operand *area,
                           uintptr_t ra)
{
    update_mxcsr_from_sse_status(env);
    cpu_stl_data_ra(env, LEGACY(area, mxcsr), env->mxcsr, ra);
    cpu_stl_data_ra(env, LEGACY(area, mxcsr_mask), 0x0000ffff, ra);
}

static void do_xsave_sse(CPUX86State *env, const X86Operand *area, uintptr_t ra)
{
    int i, nb_xmm_regs;
    target_ulong addr;

    if (env->hflags & HF_CS64_MASK) {
        nb_xmm_regs = 16;
    } else {
        nb_xmm_regs = 8;
    }

    for (i = 0; i < nb_xmm_regs; i++) {
        addr = x86_operand_part(env, area, XO(legacy.xmm_regs) + 16 * i);
        cpu_stq_data_ra(env, addr, env->xmm_regs[i].ZMM_Q(0), ra);
        cpu_stq_data_ra(env, addr + 8, env->xmm_regs[i].ZMM_Q(1), ra);
    }
}

static void do_xsave_ymmh(CPUX86State *env, const X86Operand *area,
                          unsigned offset, uintptr_t ra)
{
    int i, nb_xmm_regs;

    if (env->hflags & HF_CS64_MASK) {
        nb_xmm_regs = 16;
    } else {
        nb_xmm_regs = 8;
    }

    for (i = 0; i < nb_xmm_regs; i++, offset += 16) {
        const target_ulong at = x86_operand_part(env, area, offset);

        cpu_stq_data_ra(env, at, env->xmm_regs[i].ZMM_Q(2), ra);
        cpu_stq_data_ra(env, at + 8, env->xmm_regs[i].ZMM_Q(3), ra);
    }
}

static void do_xsave_bndregs(CPUX86State *env, const X86Operand *area,
                             unsigned offset, uintptr_t ra)
{
    int i;

    offset += offsetof(XSaveBNDREG, bnd_regs);
    for (i = 0; i < 4; i++, offset += 16) {
        const target_ulong at = x86_operand_part(env, area, offset);

        cpu_stq_data_ra(env, at, env->bnd_regs[i].lb, ra);
        cpu_stq_data_ra(env, at + 8, env->bnd_regs[i].ub, ra);
    }
}

static void do_xsave_bndcsr(CPUX86State *env, const X86Operand *area,
                            unsigned offset, uintptr_t ra)
{
    cpu_stq_data_ra(env,
                    x86_operand_part(
                        env, area, offset + offsetof(XSaveBNDCSR, bndcsr.cfgu)),
                    env->bndcs_regs.cfgu, ra);
    cpu_stq_data_ra(
        env,
        x86_operand_part(env, area, offset + offsetof(XSaveBNDCSR, bndcsr.sts)),
        env->bndcs_regs.sts, ra);
}

static void do_xsave_opmask(CPUX86State *env, const X86Operand *area,
                            unsigned offset, uintptr_t ra)
{
    int i;

    for (i = 0; i < NB_OPMASK_REGS; i++, offset += 8) {
        cpu_stq_data_ra(env, x86_operand_part(env, area, offset),
                        env->opmask_regs[i], ra);
    }
}

static void do_xsave_zmm_hi256(CPUX86State *env, const X86Operand *area,
                               unsigned offset, uintptr_t ra)
{
    int i, qword;

#ifdef TARGET_X86_64
    for (i = 0; i < 16; i++) {
        for (qword = 4; qword < 8; qword++, offset += 8) {
            cpu_stq_data_ra(env, x86_operand_part(env, area, offset),
                            env->xmm_regs[i].ZMM_Q(qword), ra);
        }
    }
#else
    for (i = 0; i < 16; i++) {
        for (qword = 4; qword < 8; qword++, offset += 8) {
            uint64_t value = i < CPU_NB_REGS
                                 ? env->xmm_regs[i].ZMM_Q(qword)
                                 : 0;

            cpu_stq_data_ra(env, x86_operand_part(env, area, offset), value,
                            ra);
        }
    }
#endif
}

static void do_xsave_hi16_zmm(CPUX86State *env, const X86Operand *area,
                              unsigned offset, uintptr_t ra)
{
    int i, qword;

    for (i = 16; i < 32; i++) {
        for (qword = 0; qword < 8; qword++, offset += 8) {
#ifdef TARGET_X86_64
            uint64_t value = env->xmm_regs[i].ZMM_Q(qword);
#else
            uint64_t value = 0;
#endif

            cpu_stq_data_ra(env, x86_operand_part(env, area, offset), value,
                            ra);
        }
    }
}

static void do_xsave_bytes(CPUX86State *env, const X86Operand *area,
                           unsigned offset, const uint8_t *state, size_t size,
                           uintptr_t ra)
{
    size_t i;

    for (i = 0; i < size; i += 8) {
        cpu_stq_data_ra(env, x86_operand_part(env, area, offset + i),
                        ldq_le_p(state + i), ra);
    }
}

static void do_xsave_xtilecfg(CPUX86State *env, const X86Operand *area,
                              unsigned offset, uintptr_t ra)
{
    do_xsave_bytes(env, area, offset, env->xtilecfg, sizeof(env->xtilecfg), ra);
}

static void do_xsave_xtiledata(CPUX86State *env, const X86Operand *area,
                               unsigned offset, uintptr_t ra)
{
    x86_clear_unused_tiles(env);
    do_xsave_bytes(env, area, offset, &env->xtiledata[0][0],
                   sizeof(env->xtiledata), ra);
}

static void do_xsave_apx(CPUX86State *env, const X86Operand *area,
                         unsigned offset, uintptr_t ra)
{
#ifdef TARGET_X86_64
    int i;

    for (i = 0; i < 16; i++, offset += 8) {
        cpu_stq_data_ra(env, x86_operand_part(env, area, offset),
                        env->apx_regs[i], ra);
    }
#endif
}

static void do_xsave_pkru(CPUX86State *env, const X86Operand *area,
                          unsigned offset, uintptr_t ra)
{
    cpu_stq_data_ra(env, x86_operand_part(env, area, offset), env->pkru, ra);
}

/* An area of FXSAVE, XSAVE or their counterparts that is not aligned is
 * #GP(0). The processor has checked four bytes of it against the segment
 * before, which through SS is another exception. */
static void check_area_alignment(CPUX86State *env, const X86Operand *area,
                                 unsigned alignment, bool write, uintptr_t ra)
{
    if (!x86_operand_allowed(env, area, 0, 4, write)) {
        x86_operand_fault(env, area, ra);
    }
    if (area->ptr & (alignment - 1)) {
        raise_exception_ra(env, EXCP0D_GPF, ra);
    }
}

/* The segment has to allow the area as a whole. Its offset wraps with the
 * address size: each cell of 16 bytes is checked where it lies. */
static void check_area_bounds(CPUX86State *env, const X86Operand *area,
                              unsigned size, bool write, uintptr_t ra)
{
    unsigned offset;

    if (area->seg < 0) {
        return;
    }
    for (offset = 0; offset < size; offset += 16) {
        if (!x86_operand_allowed(env, area, offset, MIN(16, size - offset),
                                 write)) {
            x86_operand_fault(env, area, ra);
        }
    }
}

/* Tries the memory of a part of an area. */
static bool probe_area(CPUX86State *env, const X86Operand *area,
                       unsigned offset, unsigned size, bool write, uintptr_t ra)
{
    X86AreaProbe *probe = write ? x86_probe_write : x86_probe_read;
    const unsigned end = offset + size;

    if (area->seg < 0) {
        return probe(env, area->ptr + offset, size, ra);
    }
    for (; offset < end; offset += 8) {
        if (!probe(env, x86_operand_part(env, area, offset),
                   MIN(8, end - offset), ra)) {
            return false;
        }
    }
    return true;
}

/*
 * FXSAVE and FXRSTOR through a segment with bounds. The image is 32 cells
 * of 16 bytes, and the offset of each wraps with the address size: through
 * 16-bit addresses an image that runs over 64 KiB goes on at offset 0.
 * The last byte is tried first, then every cell, so that nothing is stored
 * or loaded when one of them is out of reach.
 */
static void check_fx_image(CPUX86State *env, const X86Operand *area, bool write,
                           uintptr_t ra)
{
    check_area_bounds(env, area, 512, write, ra);
    if (!probe_area(env, area, 511, 1, write, ra) ||
        !probe_area(env, area, 0, 512, write, ra)) {
        cpu_loop_exit_restore(env_cpu(env), ra);
    }
}

void helper_fxsave(CPUX86State *env, target_ulong ptr)
{
    const X86Operand area = x86_operand(env, ptr);
    uintptr_t ra = GETPC();

    check_area_alignment(env, &area, 16, true, ra);
    /* All 512 bytes, though the last 48 are not written. */
    if (area.seg >= 0) {
        check_fx_image(env, &area, true, ra);
    } else {
        check_state_area(env, ptr, 512, 1, true, true, ra);
    }

    do_xsave_fpu(env, &area, ra);

    /* Without CR4.OSFXSR the XMM registers are left out. What happens to
     * MXCSR then depends on the processor: Intel ones save it and its
     * mask. */
    if ((env->cr[4] & CR4_OSFXSR_MASK) || IS_INTEL_CPU(env)) {
        do_xsave_mxcsr(env, &area, ra);
    }
    if (env->cr[4] & CR4_OSFXSR_MASK) {
        /* Fast FXSAVE leaves out the XMM registers */
        if (!(env->efer & MSR_EFER_FFXSR)
            || (env->hflags & HF_CPL_MASK)
            || !(env->hflags & HF_LMA_MASK)) {
            do_xsave_sse(env, &area, ra);
        }
    }
}

/*
 * XSAVE, XSAVEOPT and XRSTOR write or load nothing when any byte they would
 * write or read faults. The processor checks the last byte of the area the
 * requested features RFBM span first, and then, in address order, the parts
 * it writes or reads: the x87 state, MXCSR, which goes with SSE or AVX, the
 * XMM registers, the XSTATE_BV field a save updates, and the components
 * after the header, those in PARTS. The segment has to allow all that RFBM
 * spans, whatever is written or read of it.
 */
static void check_xsave_area(CPUX86State *env, const X86Operand *area,
                             uint64_t rfbm, uint64_t parts, bool write,
                             uintptr_t ra)
{
    const unsigned end = MAX(xsave_area_size(rfbm), XO(avx_state));
    uint32_t offset, size;
    bool ok;
    int i;

    check_area_bounds(env, area, end, write, ra);
    ok = probe_area(env, area, end - 1, 1, write, ra);
    if (ok && (parts & XSTATE_FP_MASK)) {
        ok = probe_area(env, area, 0, XO(legacy.xmm_regs), write, ra);
    }
    if (ok && (rfbm & (XSTATE_SSE_MASK | XSTATE_YMM_MASK))) {
        ok = probe_area(env, area, XO(legacy.mxcsr), write ? 8 : 4, write, ra);
    }
    if (ok && (parts & XSTATE_SSE_MASK)) {
        ok = probe_area(env, area, XO(legacy.xmm_regs),
                        sizeof(((X86LegacyXSaveArea *)0)->xmm_regs), write, ra);
    }
    if (ok && write) {
        ok = probe_area(env, area, XO(header.xstate_bv), 8, write, ra);
    }
    for (i = XSTATE_YMM_BIT; ok && i < 64; i++) {
        if (((parts >> i) & 1) && x86_xsave_component_area(i, &offset, &size)) {
            ok = probe_area(env, area, offset, size, write, ra);
        }
    }
    if (!ok) {
        cpu_loop_exit_restore(env_cpu(env), ra);
    }
}

static uint64_t get_xinuse(CPUX86State *env)
{
    uint64_t inuse = -1;
    const uint64_t explicitly_tracked =
        XSTATE_OPMASK_MASK | XSTATE_ZMM_Hi256_MASK |
        XSTATE_Hi16_ZMM_MASK | XSTATE_XTILE_CFG_MASK |
        XSTATE_XTILE_DATA_MASK | XSTATE_APX_MASK;

    /* For the most part, we don't track XINUSE.  We could calculate it
       here for all components, but it's probably less work to simply
       indicate in use.  That said, the state of BNDREGS is tracked in
       HFLAGS2.  */
    if ((env->hflags2 & HF2_MPX_IU_MASK) == 0) {
       inuse &= ~XSTATE_BNDREGS_MASK;
    }
    inuse = (inuse & ~explicitly_tracked) |
            (env->xstate_bv & explicitly_tracked);
    return inuse;
}

static void do_xsave(CPUX86State *env, target_ulong ptr, uint64_t rfbm,
                     uint64_t inuse, uint64_t opt, uintptr_t ra)
{
    const X86Operand area = x86_operand(env, ptr);
    uint64_t old_bv, new_bv;

    /* The OS must have enabled XSAVE.  */
    if (!(env->cr[4] & CR4_OSXSAVE_MASK)) {
        raise_exception_ra(env, EXCP06_ILLOP, ra);
    }

    check_area_alignment(env, &area, 64, true, ra);

    /* Never save anything not enabled by XCR0.  */
    rfbm &= env->xcr0;
    opt &= rfbm;
    check_xsave_area(env, &area, rfbm, rfbm, true, ra);

    if (opt & XSTATE_FP_MASK) {
        do_xsave_fpu(env, &area, ra);
    }
    if (rfbm & (XSTATE_SSE_MASK | XSTATE_YMM_MASK)) {
        /* MXCSR goes with SSE or AVX state, and saving it is not
           suppressed by XSAVEOPT.  */
        do_xsave_mxcsr(env, &area, ra);
    }
    if (opt & XSTATE_SSE_MASK) {
        do_xsave_sse(env, &area, ra);
    }
    if (opt & XSTATE_YMM_MASK) {
        do_xsave_ymmh(env, &area, XO(avx_state), ra);
    }
    if (opt & XSTATE_BNDREGS_MASK) {
        do_xsave_bndregs(env, &area, XO(bndreg_state), ra);
    }
    if (opt & XSTATE_BNDCSR_MASK) {
        do_xsave_bndcsr(env, &area, XO(bndcsr_state), ra);
    }
    if (opt & XSTATE_OPMASK_MASK) {
        do_xsave_opmask(env, &area, XO(opmask_state), ra);
    }
    if (opt & XSTATE_ZMM_Hi256_MASK) {
        do_xsave_zmm_hi256(env, &area, XO(zmm_hi256_state), ra);
    }
    if (opt & XSTATE_Hi16_ZMM_MASK) {
        do_xsave_hi16_zmm(env, &area, XO(hi16_zmm_state), ra);
    }
    if (opt & XSTATE_APX_MASK) {
        do_xsave_apx(env, &area, XO(apx_state), ra);
    }
    if (opt & XSTATE_PKRU_MASK) {
        do_xsave_pkru(env, &area, XO(pkru_state), ra);
    }
    if (opt & XSTATE_XTILE_CFG_MASK) {
        do_xsave_xtilecfg(env, &area, XO(xtilecfg_state), ra);
    }
    if (opt & XSTATE_XTILE_DATA_MASK) {
        do_xsave_xtiledata(env, &area, XO(xtiledata_state), ra);
    }

    /* Update the XSTATE_BV field.  */
    old_bv = cpu_ldq_data_ra(
        env, x86_operand_part(env, &area, XO(header.xstate_bv)), ra);
    new_bv = (old_bv & ~rfbm) | (inuse & rfbm);
    cpu_stq_data_ra(env, x86_operand_part(env, &area, XO(header.xstate_bv)),
                    new_bv, ra);
}

void helper_xsave(CPUX86State *env, target_ulong ptr, uint64_t rfbm)
{
    do_xsave(env, ptr, rfbm, get_xinuse(env), -1, GETPC());
}

void helper_xsaveopt(CPUX86State *env, target_ulong ptr, uint64_t rfbm)
{
    uint64_t inuse = get_xinuse(env);
    do_xsave(env, ptr, rfbm, inuse, inuse, GETPC());
}

static void do_xrstor_fpu(CPUX86State *env, const X86Operand *area,
                          uintptr_t ra)
{
    int i, fpuc, fpus, fptag;
    target_ulong addr;

    fpuc = cpu_lduw_data_ra(env, LEGACY(area, fcw), ra);
    fpus = cpu_lduw_data_ra(env, LEGACY(area, fsw), ra);
    fptag = cpu_lduw_data_ra(env, LEGACY(area, ftw), ra);
    /* The last opcode and the instruction and data pointers come back,
     * as FXSAVE and XSAVE stored them. */
    env->fpop = cpu_lduw_data_ra(env, LEGACY(area, fpop), ra) & 0x7ff;
    env->fpip = cpu_ldq_data_ra(env, LEGACY(area, fpip), ra);
    env->fpdp = cpu_ldq_data_ra(env, LEGACY(area, fpdp), ra);
    cpu_set_fpuc(env, fpuc);
    cpu_set_fpus(env, fpus);
    fptag ^= 0xff;
    for (i = 0; i < 8; i++) {
        env->fptags[i] = ((fptag >> i) & 1);
    }

    for (i = 0; i < 8; i++) {
        floatx80 tmp;

        addr = x86_operand_part(env, area, XO(legacy.fpregs) + 16 * i);
        tmp = helper_fldt(env, addr, ra);
        ST(i) = tmp;
    }
}

static uint32_t load_xrstor_mxcsr(CPUX86State *env, const X86Operand *area,
                                  uintptr_t ra)
{
    uint32_t mxcsr = cpu_ldl_data_ra(env, LEGACY(area, mxcsr), ra);

    if (mxcsr & 0xffff0000U) {
        raise_exception_ra(env, EXCP0D_GPF, ra);
    }
    return mxcsr;
}

static void do_xrstor_sse(CPUX86State *env, const X86Operand *area,
                          uintptr_t ra)
{
    int i, nb_xmm_regs;
    target_ulong addr;

    if (env->hflags & HF_CS64_MASK) {
        nb_xmm_regs = 16;
    } else {
        nb_xmm_regs = 8;
    }

    for (i = 0; i < nb_xmm_regs; i++) {
        addr = x86_operand_part(env, area, XO(legacy.xmm_regs) + 16 * i);
        env->xmm_regs[i].ZMM_Q(0) = cpu_ldq_data_ra(env, addr, ra);
        env->xmm_regs[i].ZMM_Q(1) = cpu_ldq_data_ra(env, addr + 8, ra);
    }
}

static void do_xrstor_ymmh(CPUX86State *env, const X86Operand *area,
                           unsigned offset, uintptr_t ra)
{
    int i, nb_xmm_regs;

    if (env->hflags & HF_CS64_MASK) {
        nb_xmm_regs = 16;
    } else {
        nb_xmm_regs = 8;
    }

    for (i = 0; i < nb_xmm_regs; i++, offset += 16) {
        const target_ulong at = x86_operand_part(env, area, offset);

        env->xmm_regs[i].ZMM_Q(2) = cpu_ldq_data_ra(env, at, ra);
        env->xmm_regs[i].ZMM_Q(3) = cpu_ldq_data_ra(env, at + 8, ra);
    }
}

static void do_clear_sse(CPUX86State *env)
{
    int i, nb_xmm_regs;

    if (env->hflags & HF_CS64_MASK) {
        nb_xmm_regs = 16;
    } else {
        nb_xmm_regs = 8;
    }

    for (i = 0; i < nb_xmm_regs; i++) {
        env->xmm_regs[i].ZMM_Q(0) = 0;
        env->xmm_regs[i].ZMM_Q(1) = 0;
    }
}

static void do_clear_ymmh(CPUX86State *env)
{
    int i, nb_xmm_regs;

    if (env->hflags & HF_CS64_MASK) {
        nb_xmm_regs = 16;
    } else {
        nb_xmm_regs = 8;
    }

    for (i = 0; i < nb_xmm_regs; i++) {
        env->xmm_regs[i].ZMM_Q(2) = 0;
        env->xmm_regs[i].ZMM_Q(3) = 0;
    }
}

static void do_xrstor_bndregs(CPUX86State *env, const X86Operand *area,
                              unsigned offset, uintptr_t ra)
{
    int i;

    offset += offsetof(XSaveBNDREG, bnd_regs);
    for (i = 0; i < 4; i++, offset += 16) {
        const target_ulong at = x86_operand_part(env, area, offset);

        env->bnd_regs[i].lb = cpu_ldq_data_ra(env, at, ra);
        env->bnd_regs[i].ub = cpu_ldq_data_ra(env, at + 8, ra);
    }
}

static void do_xrstor_bndcsr(CPUX86State *env, const X86Operand *area,
                             unsigned offset, uintptr_t ra)
{
    /* FIXME: Extend highest implemented bit of linear address.  */
    env->bndcs_regs.cfgu = cpu_ldq_data_ra(
        env,
        x86_operand_part(env, area,
                         offset + offsetof(XSaveBNDCSR, bndcsr.cfgu)),
        ra);
    env->bndcs_regs.sts = cpu_ldq_data_ra(
        env,
        x86_operand_part(env, area, offset + offsetof(XSaveBNDCSR, bndcsr.sts)),
        ra);
}

static void do_xrstor_opmask(CPUX86State *env, const X86Operand *area,
                             unsigned offset, uintptr_t ra)
{
    int i;

    for (i = 0; i < NB_OPMASK_REGS; i++, offset += 8) {
        env->opmask_regs[i] =
            cpu_ldq_data_ra(env, x86_operand_part(env, area, offset), ra);
    }
}

static void do_clear_opmask(CPUX86State *env)
{
    memset(env->opmask_regs, 0, sizeof(env->opmask_regs));
}

static void do_xrstor_zmm_hi256(CPUX86State *env, const X86Operand *area,
                                unsigned offset, uintptr_t ra)
{
    int i, qword;
#ifdef TARGET_X86_64
    const int count = 16;
#else
    const int count = CPU_NB_REGS;
#endif

    for (i = 0; i < count; i++) {
        for (qword = 4; qword < 8; qword++, offset += 8) {
            env->xmm_regs[i].ZMM_Q(qword) =
                cpu_ldq_data_ra(env, x86_operand_part(env, area, offset), ra);
        }
    }
}

static void do_clear_zmm_hi256(CPUX86State *env)
{
    int i, qword;
#ifdef TARGET_X86_64
    const int count = 16;
#else
    const int count = CPU_NB_REGS;
#endif

    for (i = 0; i < count; i++) {
        for (qword = 4; qword < 8; qword++) {
            env->xmm_regs[i].ZMM_Q(qword) = 0;
        }
    }
}

static void do_xrstor_hi16_zmm(CPUX86State *env, const X86Operand *area,
                               unsigned offset, uintptr_t ra)
{
#ifdef TARGET_X86_64
    int i, qword;

    for (i = 16; i < 32; i++) {
        for (qword = 0; qword < 8; qword++, offset += 8) {
            env->xmm_regs[i].ZMM_Q(qword) =
                cpu_ldq_data_ra(env, x86_operand_part(env, area, offset), ra);
        }
    }
#else
    (void)env;
    (void)area;
    (void)offset;
    (void)ra;
#endif
}

static void do_clear_hi16_zmm(CPUX86State *env)
{
#ifdef TARGET_X86_64
    memset(&env->xmm_regs[16], 0, 16 * sizeof(env->xmm_regs[16]));
#else
    (void)env;
#endif
}

static void do_xrstor_bytes(CPUX86State *env, const X86Operand *area,
                            unsigned offset, uint8_t *state, size_t size,
                            uintptr_t ra)
{
    size_t i;

    for (i = 0; i < size; i += 8) {
        stq_le_p(
            state + i,
            cpu_ldq_data_ra(env, x86_operand_part(env, area, offset + i), ra));
    }
}

static bool xrstor_xtilecfg_palette1_valid(const uint8_t config[64])
{
    unsigned int i;

    if (config[0] != 1) {
        return false;
    }
    for (i = 2; i < 16; i++) {
        if (config[i]) {
            return false;
        }
    }
    for (i = 32; i < 48; i++) {
        if (config[i]) {
            return false;
        }
    }
    for (i = 56; i < 64; i++) {
        if (config[i]) {
            return false;
        }
    }
    for (i = 0; i < 8; i++) {
        const unsigned int offset = 16 + i * 2;
        const uint16_t colsb =
            config[offset] | ((uint16_t)config[offset + 1] << 8);
        const uint8_t rows = config[48 + i];

        if (colsb > 64 || rows > 16 || ((colsb == 0) != (rows == 0))) {
            return false;
        }
    }
    return true;
}

static void do_xrstor_xtilecfg(CPUX86State *env, const X86Operand *area,
                               unsigned offset, uintptr_t ra)
{
    uint8_t config[64];

    do_xrstor_bytes(env, area, offset, config, sizeof(config), ra);
    if (xrstor_xtilecfg_palette1_valid(config)) {
        x86_clear_unused_tiles(env);
        memcpy(env->xtilecfg, config, sizeof(env->xtilecfg));
    } else {
        /* Palette zero and unsupported/invalid palettes restore init state. */
        memset(env->xtilecfg, 0, sizeof(env->xtilecfg));
    }
}

static void do_xrstor_xtiledata(CPUX86State *env, const X86Operand *area,
                                unsigned offset, uintptr_t ra)
{
    do_xrstor_bytes(env, area, offset, &env->xtiledata[0][0],
                    sizeof(env->xtiledata), ra);
}

static void do_clear_xtilecfg(CPUX86State *env)
{
    memset(env->xtilecfg, 0, sizeof(env->xtilecfg));
}

static void do_clear_xtiledata(CPUX86State *env)
{
    memset(env->xtiledata, 0, sizeof(env->xtiledata));
}

static void do_xrstor_apx(CPUX86State *env, const X86Operand *area,
                          unsigned offset, uintptr_t ra)
{
#ifdef TARGET_X86_64
    int i;

    for (i = 0; i < 16; i++, offset += 8) {
        env->apx_regs[i] =
            cpu_ldq_data_ra(env, x86_operand_part(env, area, offset), ra);
    }
#endif
}

static void do_clear_apx(CPUX86State *env)
{
#ifdef TARGET_X86_64
    memset(env->apx_regs, 0, sizeof(env->apx_regs));
#endif
}

static void do_xrstor_pkru(CPUX86State *env, const X86Operand *area,
                           unsigned offset, uintptr_t ra)
{
    env->pkru = cpu_ldq_data_ra(env, x86_operand_part(env, area, offset), ra);
}

void helper_fxrstor(CPUX86State *env, target_ulong ptr)
{
    const X86Operand area = x86_operand(env, ptr);
    uintptr_t ra = GETPC();
    uint32_t mxcsr = 0;
    bool restore_mxcsr;

    check_area_alignment(env, &area, 16, false, ra);
    /* A fault on any of the 512 bytes, the 48 unread ones at the end
     * included, comes before the MXCSR check and leaves the state alone. */
    if (area.seg >= 0) {
        check_fx_image(env, &area, false, ra);
    } else {
        check_state_area(env, ptr, 512, 1, false, true, ra);
    }

    /* As FXSAVE: Intel processors load MXCSR without CR4.OSFXSR too. */
    restore_mxcsr = (env->cr[4] & CR4_OSFXSR_MASK) || IS_INTEL_CPU(env);
    if (restore_mxcsr) {
        /* Reject reserved MXCSR bits before modifying any x87/SSE state. */
        mxcsr = load_xrstor_mxcsr(env, &area, ra);
    }

    do_xrstor_fpu(env, &area, ra);

    if (restore_mxcsr) {
        cpu_set_mxcsr(env, mxcsr);
    }
    if (env->cr[4] & CR4_OSFXSR_MASK) {
        /* Fast FXRSTOR leaves out the XMM registers */
        if (!(env->efer & MSR_EFER_FFXSR)
            || (env->hflags & HF_CPL_MASK)
            || !(env->hflags & HF_LMA_MASK)) {
            do_xrstor_sse(env, &area, ra);
        }
    }
}

void helper_xrstor(CPUX86State *env, target_ulong ptr, uint64_t rfbm)
{
    const X86Operand area = x86_operand(env, ptr);
    uintptr_t ra = GETPC();
    uint64_t xstate_bv, xcomp_bv, reserve0;
    uint32_t mxcsr = 0;

    rfbm &= env->xcr0;

    /* The OS must have enabled XSAVE.  */
    if (!(env->cr[4] & CR4_OSXSAVE_MASK)) {
        raise_exception_ra(env, EXCP06_ILLOP, ra);
    }

    check_area_alignment(env, &area, 64, false, ra);
    /* The legacy area and the header, then what the header says; the E-cores
     * check the components behind it later, as here, the P-cores with it. */
    check_area_bounds(env, &area, XO(avx_state), false, ra);

    /* The processor reads XCOMP_BV first.  */
    xcomp_bv = cpu_ldq_data_ra(
        env, x86_operand_part(env, &area, XO(header.xcomp_bv)), ra);
    xstate_bv = cpu_ldq_data_ra(
        env, x86_operand_part(env, &area, XO(header.xstate_bv)), ra);
    reserve0 = cpu_ldq_data_ra(
        env, x86_operand_part(env, &area, XO(header.reserve0)), ra);

    if ((int64_t)xcomp_bv < 0) {
        /* FIXME: Compact form.  */
        raise_exception_ra(env, EXCP0D_GPF, ra);
    }

    /* Standard form.  */

    /* The XSTATE_BV field must not set bits not present in XCR0.  */
    if (xstate_bv & ~env->xcr0) {
        raise_exception_ra(env, EXCP0D_GPF, ra);
    }

    /* Bytes 23:8 of the header, XCOMP_BV and the field after it, must be
       zero, as Vol 1, Sec 13.8.1 says; the processor ignores the rest of
       the header in the standard form.  */
    if (xcomp_bv || reserve0) {
        raise_exception_ra(env, EXCP0D_GPF, ra);
    }

    /* A fault comes before a bad MXCSR, and both before any state is
       restored.  */
    check_xsave_area(env, &area, rfbm, rfbm & xstate_bv, false, ra);
    if (rfbm & (XSTATE_SSE_MASK | XSTATE_YMM_MASK)) {
        mxcsr = load_xrstor_mxcsr(env, &area, ra);
    }

    if (rfbm & XSTATE_FP_MASK) {
        if (xstate_bv & XSTATE_FP_MASK) {
            do_xrstor_fpu(env, &area, ra);
        } else {
            do_fninit(env);
            memset(env->fpregs, 0, sizeof(env->fpregs));
        }
    }
    if (rfbm & (XSTATE_SSE_MASK | XSTATE_YMM_MASK)) {
        /* Note that the standard form of XRSTOR loads MXCSR from memory
           whether or not the XSTATE_BV bit is set, with SSE or AVX.  */
        cpu_set_mxcsr(env, mxcsr);
    }
    if (rfbm & XSTATE_SSE_MASK) {
        if (xstate_bv & XSTATE_SSE_MASK) {
            do_xrstor_sse(env, &area, ra);
        } else {
            do_clear_sse(env);
        }
    }
    if (rfbm & XSTATE_YMM_MASK) {
        if (xstate_bv & XSTATE_YMM_MASK) {
            do_xrstor_ymmh(env, &area, XO(avx_state), ra);
        } else {
            do_clear_ymmh(env);
        }
    }
    if (rfbm & XSTATE_BNDREGS_MASK) {
        if (xstate_bv & XSTATE_BNDREGS_MASK) {
            do_xrstor_bndregs(env, &area, XO(bndreg_state), ra);
            env->hflags2 |= HF2_MPX_IU_MASK;
        } else {
            memset(env->bnd_regs, 0, sizeof(env->bnd_regs));
            env->hflags2 &= ~HF2_MPX_IU_MASK;
        }
    }
    if (rfbm & XSTATE_BNDCSR_MASK) {
        if (xstate_bv & XSTATE_BNDCSR_MASK) {
            do_xrstor_bndcsr(env, &area, XO(bndcsr_state), ra);
        } else {
            memset(&env->bndcs_regs, 0, sizeof(env->bndcs_regs));
        }
        cpu_sync_bndcs_hflags(env);
    }
    if (rfbm & XSTATE_OPMASK_MASK) {
        if (xstate_bv & XSTATE_OPMASK_MASK) {
            do_xrstor_opmask(env, &area, XO(opmask_state), ra);
            env->xstate_bv |= XSTATE_OPMASK_MASK;
        } else {
            do_clear_opmask(env);
            env->xstate_bv &= ~XSTATE_OPMASK_MASK;
        }
    }
    if (rfbm & XSTATE_ZMM_Hi256_MASK) {
        if (xstate_bv & XSTATE_ZMM_Hi256_MASK) {
            do_xrstor_zmm_hi256(env, &area, XO(zmm_hi256_state), ra);
            env->xstate_bv |= XSTATE_ZMM_Hi256_MASK;
        } else {
            do_clear_zmm_hi256(env);
            env->xstate_bv &= ~XSTATE_ZMM_Hi256_MASK;
        }
    }
    if (rfbm & XSTATE_Hi16_ZMM_MASK) {
        if (xstate_bv & XSTATE_Hi16_ZMM_MASK) {
            do_xrstor_hi16_zmm(env, &area, XO(hi16_zmm_state), ra);
            env->xstate_bv |= XSTATE_Hi16_ZMM_MASK;
        } else {
            do_clear_hi16_zmm(env);
            env->xstate_bv &= ~XSTATE_Hi16_ZMM_MASK;
        }
    }
    if (rfbm & XSTATE_APX_MASK) {
        if (xstate_bv & XSTATE_APX_MASK) {
            do_xrstor_apx(env, &area, XO(apx_state), ra);
            env->xstate_bv |= XSTATE_APX_MASK;
        } else {
            do_clear_apx(env);
            env->xstate_bv &= ~XSTATE_APX_MASK;
        }
    }
    if (rfbm & XSTATE_PKRU_MASK) {
        uint64_t old_pkru = env->pkru;
        if (xstate_bv & XSTATE_PKRU_MASK) {
            do_xrstor_pkru(env, &area, XO(pkru_state), ra);
        } else {
            env->pkru = 0;
        }
        if (env->pkru != old_pkru) {
            CPUState *cs = env_cpu(env);
            tlb_flush(cs);
        }
    }
    if (rfbm & XSTATE_XTILE_CFG_MASK) {
        if (xstate_bv & XSTATE_XTILE_CFG_MASK) {
            do_xrstor_xtilecfg(env, &area, XO(xtilecfg_state), ra);
            if (env->xtilecfg[0] == 0) {
                /* XRSTOR initializes an unsupported or palette-zero
                 * configuration instead of faulting.  Keep XINUSE in sync
                 * with that architectural init state. */
                env->xstate_bv &= ~XSTATE_XTILE_CFG_MASK;
            } else {
                env->xstate_bv |= XSTATE_XTILE_CFG_MASK;
            }
        } else {
            do_clear_xtilecfg(env);
            env->xstate_bv &= ~XSTATE_XTILE_CFG_MASK;
        }
    }
    if (rfbm & XSTATE_XTILE_DATA_MASK) {
        if (xstate_bv & XSTATE_XTILE_DATA_MASK) {
            do_xrstor_xtiledata(env, &area, XO(xtiledata_state), ra);
            env->xstate_bv |= XSTATE_XTILE_DATA_MASK;
        } else {
            do_clear_xtiledata(env);
            env->xstate_bv &= ~XSTATE_XTILE_DATA_MASK;
        }
    }
}

#undef XO

uint64_t helper_xgetbv(CPUX86State *env, uint32_t ecx)
{
    /* The OS must have enabled XSAVE.  */
    if (!(env->cr[4] & CR4_OSXSAVE_MASK)) {
        raise_exception_ra(env, EXCP06_ILLOP, GETPC());
    }

    switch (ecx) {
    case 0:
        return env->xcr0;
    case 1:
        if (env->features[FEAT_XSAVE] & CPUID_XSAVE_XGETBV1) {
            return env->xcr0 & get_xinuse(env);
        }
        break;
    }
    raise_exception_ra(env, EXCP0D_GPF, GETPC());
}

void helper_xsetbv(CPUX86State *env, uint32_t ecx, uint64_t mask)
{
    uint32_t dummy, ena_lo, ena_hi;
    uint64_t ena;
    const uint64_t avx512_state =
        XSTATE_OPMASK_MASK | XSTATE_ZMM_Hi256_MASK |
        XSTATE_Hi16_ZMM_MASK;
    const uint64_t tile_state =
        XSTATE_XTILE_CFG_MASK | XSTATE_XTILE_DATA_MASK;

    /* The OS must have enabled XSAVE.  */
    if (!(env->cr[4] & CR4_OSXSAVE_MASK)) {
        raise_exception_ra(env, EXCP06_ILLOP, GETPC());
    }

    /* This intercept comes in front of #GP. */
    cpu_svm_check_intercept_param(env, SVM_EXIT_XSETBV, 0, GETPC());

    /* Only XCR0 is defined at present; the FPU may not be disabled.  */
    if ((env->hflags & HF_CPL_MASK) != 0 || ecx != 0 ||
        (mask & XSTATE_FP_MASK) == 0) {
        goto do_gpf;
    }

    /* YMM state depends on SSE state and cannot be enabled on its own. */
    if ((mask & (XSTATE_SSE_MASK | XSTATE_YMM_MASK)) == XSTATE_YMM_MASK) {
        goto do_gpf;
    }

    /* AVX-512 state is enabled as one group and depends on SSE and YMM. */
    if ((mask & avx512_state) &&
        ((mask & avx512_state) != avx512_state ||
         (mask & (XSTATE_SSE_MASK | XSTATE_YMM_MASK)) !=
             (XSTATE_SSE_MASK | XSTATE_YMM_MASK))) {
        goto do_gpf;
    }

    /* TILECFG and TILEDATA are enabled and disabled as one unit. */
    if ((mask & tile_state) && (mask & tile_state) != tile_state) {
        goto do_gpf;
    }

    /* Disallow enabling unimplemented features.  */
    cpu_x86_cpuid(env, 0x0d, 0, &ena_lo, &dummy, &dummy, &ena_hi);
    ena = ((uint64_t)ena_hi << 32) | ena_lo;
    if (mask & ~ena) {
        goto do_gpf;
    }

    /* Disallow enabling only half of MPX.  */
    if ((mask ^ (mask * (XSTATE_BNDCSR_MASK / XSTATE_BNDREGS_MASK)))
        & XSTATE_BNDCSR_MASK) {
        goto do_gpf;
    }

    env->xcr0 = mask;
    cpu_sync_bndcs_hflags(env);
    return;

 do_gpf:
    raise_exception_ra(env, EXCP0D_GPF, GETPC());
}

/* MMX/SSE */
/* XXX: optimize by storing fptt and fptags in the static cpu state */

#define SSE_DAZ             0x0040
#define SSE_IM              0x0080
#define SSE_OM              0x0400
#define SSE_UM              0x0800
#define SSE_RC_MASK         0x6000
#define SSE_RC_NEAR         0x0000
#define SSE_RC_DOWN         0x2000
#define SSE_RC_UP           0x4000
#define SSE_RC_CHOP         0x6000
#define SSE_FZ              0x8000
#define SSE_MODES           (SSE_RC_MASK | SSE_DAZ | SSE_FZ)

void update_mxcsr_status(CPUX86State *env)
{
    uint32_t mxcsr = env->mxcsr;
    int rnd_type;

    /* set rounding mode */
    switch (mxcsr & SSE_RC_MASK) {
    default:
    case SSE_RC_NEAR:
        rnd_type = float_round_nearest_even;
        break;
    case SSE_RC_DOWN:
        rnd_type = float_round_down;
        break;
    case SSE_RC_UP:
        rnd_type = float_round_up;
        break;
    case SSE_RC_CHOP:
        rnd_type = float_round_to_zero;
        break;
    }
    set_float_rounding_mode(rnd_type, &env->sse_status);

    set_float_exception_flags(
        ((mxcsr & FPUS_IE) ? float_flag_invalid : 0) |
        ((mxcsr & FPUS_DE) ? float_flag_input_denormal : 0) |
        ((mxcsr & FPUS_ZE) ? float_flag_divbyzero : 0) |
        ((mxcsr & FPUS_OE) ? float_flag_overflow : 0) |
        ((mxcsr & FPUS_UE) ? float_flag_underflow : 0) |
        ((mxcsr & FPUS_PE) ? float_flag_inexact : 0),
        &env->sse_status);

    /* set denormals are zero */
    set_flush_inputs_to_zero((mxcsr & SSE_DAZ) ? 1 : 0, &env->sse_status);

    /* set flush to zero */
    set_flush_to_zero((mxcsr & SSE_FZ) ? 1 : 0, &env->sse_status);
    set_flush_after_rounding(true, &env->sse_status);
    set_x86_unmasked(((mxcsr & SSE_OM) ? 0 : float_flag_overflow) |
                         ((mxcsr & SSE_UM) ? 0 : float_flag_underflow),
                     &env->sse_status);

    /* With an exception unmasked, translated SSE and AVX instructions check
     * for it. */
    if (((mxcsr >> 7) & 0x3f) != 0x3f) {
        env->hflags |= HF_SIMD_EXC_MASK;
    } else {
        env->hflags &= ~HF_SIMD_EXC_MASK;
    }
    env->sse_news = SSE_MODES | (~mxcsr & 0x3f);
    if (mxcsr & SSE_MODES) {
        env->hflags |= HF_MXCSR_MASK;
        env->sse_news |= SSE_IM;
    } else {
        env->hflags &= ~HF_MXCSR_MASK;
    }
}

/* The MXCSR flags SoftFloat's SSE flags stand for. */
static uint32_t sse_mxcsr_flags(CPUX86State *env, int flags)
{
    return ((flags & float_flag_invalid) ? FPUS_IE : 0) |
           ((flags & float_flag_input_denormal) && !(env->mxcsr & SSE_DAZ)
                ? FPUS_DE
                : 0) |
           ((flags & float_flag_divbyzero) ? FPUS_ZE : 0) |
           ((flags & float_flag_overflow) ? FPUS_OE : 0) |
           ((flags & float_flag_underflow) ? FPUS_UE : 0) |
           ((flags & float_flag_inexact) ? FPUS_PE : 0) |
           ((flags & float_flag_output_denormal) ? (FPUS_UE | FPUS_PE) : 0);
}

/* Whether the current instruction raised an exception that MXCSR leaves
 * unmasked; SoftFloat's flags hold only its own while one is unmasked. */
static inline bool sse_unmasked_raised(CPUX86State *env)
{
    return (env->hflags & HF_SIMD_EXC_MASK) &&
           (sse_mxcsr_flags(env, get_float_exception_flags(&env->sse_status)) &
            ~(env->mxcsr >> 7) & 0x3f);
}

void update_mxcsr_from_sse_status(CPUX86State *env)
{
    env->mxcsr |=
        sse_mxcsr_flags(env, get_float_exception_flags(&env->sse_status));
    env->sse_news &= ~(env->mxcsr & 0x3f);
}

#ifdef TCG_TARGET_SSE_SLOW_PATH
static void x86_sse_news_begin(CPUX86State *env)
{
    if (env->sse_csr & SSE_MODES) {
        _mm_setcsr(X86_MXCSR_RESET);
    }
}

static void x86_sse_news_end(CPUX86State *env)
{
    update_mxcsr_from_sse_status(env);
    if (_mm_getcsr() & env->sse_news) {
        _mm_setcsr(X86_MXCSR_RESET);
    }
}

/*
 * Does an instruction that translated code let the host execute, and whose
 * result it has not stored: by the host's flags it raised an exception that
 * MXCSR does not hold, or they are old; or a callback changed a mode.
 */
void x86_sse_news(CPUX86State *env, uint64_t operands, const void *model)
{
    char *const state = (char *)env;
    char *const dst = state + (operands & 0xffff);
    ZMMReg *const s = (ZMMReg *)(state + ((operands >> 32) & 0xffff));
    ZMMReg d[2];

    x86_sse_news_begin(env);
    memcpy(&d[0], state + ((operands >> 16) & 0xffff), 16);
    if (operands & X86_SSE_WITH_IMM) {
        memcpy(&d[1], dst, 16);
        ((X86SSEModelImm *)model)(env, d, s, operands >> 56);
    } else {
        ((X86SSEModel *)model)(env, d, s);
    }
    memcpy(dst, &d[0], (operands >> 48) & 0x7f);
    x86_sse_news_end(env);
}

/* The same for one that gives an integer, or flags. */
uint64_t x86_sse_news_value(CPUX86State *env, uint64_t operands,
                            const void *model)
{
    char *const state = (char *)env;
    ZMMReg *const s = (ZMMReg *)(state + ((operands >> 32) & 0xffff));
    /* Translated code may hold a newer value of it in a register. */
    const target_ulong cc_src = env->cc_src;
    uint64_t value;

    x86_sse_news_begin(env);
    switch ((operands >> 48) & 0x7f) {
    case 4:
        value = (uint32_t)((X86SSEModel32 *)model)(env, s);
        break;
    case 8:
        value = ((X86SSEModel64 *)model)(env, s);
        break;
    default:
        ((X86SSEModel *)model)(
            env, (ZMMReg *)(state + ((operands >> 16) & 0xffff)), s);
        value = env->cc_src;
        env->cc_src = cc_src;
        break;
    }
    x86_sse_news_end(env);
    return value;
}
#endif

/*
 * Records in MXCSR the exceptions, given as MXCSR flags, that an SSE, AVX
 * or AVX-512 instruction raised, keeping the flags SoftFloat holds, and
 * delivers one MXCSR leaves unmasked; the instruction has then written
 * nothing. An unmasked IE, DE or ZE stops it before it computes, so it
 * reports those of the three that any element raised. Otherwise every
 * element is computed and all their flags are reported.
 */
void x86_raise_simd_exceptions(CPUX86State *env, uint32_t raised,
                               uintptr_t ra)
{
    const uint32_t unmasked = raised & ~(env->mxcsr >> 7) & 0x3f;
    const uint32_t before = FPUS_IE | FPUS_DE | FPUS_ZE;

    if (unmasked & before) {
        raised &= before;
    }
    update_mxcsr_from_sse_status(env);
    cpu_set_mxcsr(env, env->mxcsr | raised);
    if (unmasked) {
        if (!(env->cr[4] & CR4_OSXMMEXCPT_MASK)) {
            raise_exception_ra(env, EXCP06_ILLOP, ra);
        }
        raise_exception_ra(env, EXCP13_XM, ra);
    }
}

/*
 * Around an SSE or AVX instruction while MXCSR unmasks an exception. When
 * the instruction raises an exception that is unmasked, the processor
 * writes no destination and sets only the flags described below before
 * #XM. The begin helper saves what the instruction may write and moves
 * SoftFloat's flags into MXCSR, so that they then hold only this
 * instruction's own and none is lost if it faults.
 */
void helper_simd_exc_begin(CPUX86State *env, uint32_t reg, uint32_t rm)
{
    env->simd_undo.index[0] = reg;
    env->simd_undo.index[1] = rm;
    env->simd_undo.xmm[0] = env->xmm_regs[reg];
    env->simd_undo.xmm[1] = env->xmm_regs[rm];
    env->simd_undo.mmx = env->fpregs[reg & 7];
    memcpy(env->simd_undo.regs, env->regs, sizeof(env->simd_undo.regs));
    env->simd_undo.cc_src = env->cc_src;
    update_mxcsr_from_sse_status(env);
    set_float_exception_flags(0, &env->sse_status);
}

/* After the instruction computes, and before it stores to memory. The
 * processor makes the x87-to-MMX transition of an MMX operand even when
 * it raises #XM, so the x87 tags stay as they are. */
static void simd_exc_end(CPUX86State *env, uintptr_t ra)
{
    const int flags = get_float_exception_flags(&env->sse_status);
    const uint32_t raised = sse_mxcsr_flags(env, flags);

    if (likely(!(raised & ~(env->mxcsr >> 7) & 0x3f))) {
        return;
    }
    env->xmm_regs[env->simd_undo.index[1]] = env->simd_undo.xmm[1];
    env->xmm_regs[env->simd_undo.index[0]] = env->simd_undo.xmm[0];
    env->fpregs[env->simd_undo.index[0] & 7] = env->simd_undo.mmx;
    memcpy(env->regs, env->simd_undo.regs, sizeof(env->simd_undo.regs));
    env->cc_src = env->simd_undo.cc_src;
    set_float_exception_flags(0, &env->sse_status);
    x86_raise_simd_exceptions(env, raised, ra);
}

void helper_simd_exc_end(CPUX86State *env)
{
    simd_exc_end(env, GETPC());
}

/*
 * VCVTPS2PH to memory. An exception that MXCSR unmasks comes in front of a
 * fault of the store, as on the P-cores of an Intel Core i9-13900H; its
 * E-cores report the fault. A store that faults leaves MXCSR as it was, as
 * the manual says of every fault and as those E-cores do; the P-cores keep
 * the flags of the conversion. DESC holds the source register, bit 4 for one
 * of 256 bits, and the immediate from bit 8.
 */
void helper_vcvtps2ph_store(CPUX86State *env, target_ulong address,
                            uint32_t desc)
{
    const ZMMReg *source = &env->xmm_regs[desc & 0xf];
    const int halves = desc & 0x10 ? 2 : 1;
    const int before = get_float_exception_flags(&env->sse_status);
    const uintptr_t ra = GETPC();
    ZMMReg half, result;
    uint8_t *host;
    int raised;
    int i;

    for (i = 0; i < halves; i++) {
        half.ZMM_Q(0) = source->ZMM_Q(2 * i);
        half.ZMM_Q(1) = source->ZMM_Q(2 * i + 1);
        helper_cvtps2ph(env, &half, &half, desc >> 8);
        result.ZMM_Q(i) = half.ZMM_Q(0);
    }
    if (env->hflags & HF_SIMD_EXC_MASK) {
        simd_exc_end(env, ra);
    }
    host = x86_plain_store_host(env, address, 8 * halves);
    if (likely(host)) {
        for (i = 0; i < halves; i++) {
            stq_le_p(host + 8 * i, result.ZMM_Q(i));
        }
        return;
    }
    raised = get_float_exception_flags(&env->sse_status);
    set_float_exception_flags(before, &env->sse_status);
    for (i = 0; i < halves; i++) {
        if (!x86_evex_store_preflight(env, address + 8 * i, 8, result.ZMM_Q(i),
                                      ra)) {
            cpu_loop_exit_restore(env_cpu(env), ra);
        }
    }
    set_float_exception_flags(raised, &env->sse_status);
    for (i = 0; i < halves; i++) {
        cpu_stq_data_ra(env, address + 8 * i, result.ZMM_Q(i), ra);
    }
}

void helper_update_mxcsr(CPUX86State *env)
{
    update_mxcsr_from_sse_status(env);
}

void helper_ldmxcsr(CPUX86State *env, uint32_t val)
{
    if (val & 0xffff0000U) {
        raise_exception_ra(env, EXCP0D_GPF, GETPC());
    }
    cpu_set_mxcsr(env, val);
}

void helper_vtest(CPUX86State *env, void *dptr, void *sptr,
                  uint32_t element_bits)
{
    ZMMReg *d = dptr;
    ZMMReg *s = sptr;
    uint64_t zf = 0;
    uint64_t cf = 0;

    if (element_bits == 32) {
        for (int i = 0; i < 4; i++) {
            zf |= (s->ZMM_L(i) & d->ZMM_L(i)) & UINT32_C(0x80000000);
            cf |= (s->ZMM_L(i) & ~d->ZMM_L(i)) & UINT32_C(0x80000000);
        }
    } else {
        for (int i = 0; i < 2; i++) {
            zf |= (s->ZMM_Q(i) & d->ZMM_Q(i)) &
                  UINT64_C(0x8000000000000000);
            cf |= (s->ZMM_Q(i) & ~d->ZMM_Q(i)) &
                  UINT64_C(0x8000000000000000);
        }
    }

    CC_SRC = (zf ? 0 : CC_Z) | (cf ? 0 : CC_C);
}

/* An instruction that uses MMX registers, and EMMS, first raise a pending
 * x87 exception as #MF. */
void helper_enter_mmx(CPUX86State *env)
{
    if (unlikely(env->fpus & FPUS_SE) && (env->cr[0] & CR0_NE_MASK)) {
        raise_exception_ra(env, EXCP10_COPR, GETPC());
    }
    env->fpstt = 0;
    *(uint32_t *)(env->fptags) = 0;
    *(uint32_t *)(env->fptags + 4) = 0;
}

void helper_emms(CPUX86State *env)
{
    if (unlikely(env->fpus & FPUS_SE) && (env->cr[0] & CR0_NE_MASK)) {
        raise_exception_ra(env, EXCP10_COPR, GETPC());
    }
    /* set to empty state */
    *(uint32_t *)(env->fptags) = 0x01010101;
    *(uint32_t *)(env->fptags + 4) = 0x01010101;
}

/* XXX: suppress */
void helper_movq(CPUX86State *env, void *d, void *s)
{
    *(uint64_t *)d = *(uint64_t *)s;
}

#include "reciprocal-estimates.h"

#define SHIFT 0
#include "ops_sse.h"

#define SHIFT 1
#include "ops_sse.h"
