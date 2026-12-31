/* Unicorn Emulator Engine */
/* Modified by NeverD contributors, 2026-12-30: packed register buffers. */
/* Modified by NeverD contributors, 2026-12-30: hardwired zero registers. */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-23: the DSP accumulators and
   DSPControl fields; the MSA vector registers and MSACSR. */
/* Modified by NeverD contributors, 2026-12-24: a PC set through the API has no
   branch pending.
   Modified by NeverD contributors, 2026-12-25: unless the CPU is there.
   Modified by NeverD contributors, 2026-12-27: the query of the mode; what
   the TLB has of another address space goes when a context is restored. */

/* Modified by NeverD contributors, 2026-12-31:
 * skip known-zero thread contexts on repeated copies. */
#include "sysemu/cpus.h"
#include "cpu.h"
#include "unicorn_common.h"
#include "uc_priv.h"
#include "unicorn.h"
#include "internal.h"

/* What says which 64-bit segments there are */
#define STATUS_SEGMENTS (1 << CP0St_KX | 1 << CP0St_SX | 1 << CP0St_UX)

MIPSCPU *cpu_mips_init(struct uc_struct *uc);

static void mips_set_pc(struct uc_struct *uc, uint64_t address)
{
    ((CPUMIPSState *)uc->cpu->env_ptr)->active_tc.PC =
        address & ~(uint64_t)1ULL;
    if (address & 1) {
        ((CPUMIPSState *)uc->cpu->env_ptr)->hflags |= MIPS_HFLAG_M16;
    } else {
        ((CPUMIPSState *)uc->cpu->env_ptr)->hflags &= ~(MIPS_HFLAG_M16);
    }
    ((CPUMIPSState *)uc->cpu->env_ptr)->hflags &= ~MIPS_HFLAG_BMASK;
}

static uint64_t mips_get_pc(struct uc_struct *uc)
{
    return ((CPUMIPSState *)uc->cpu->env_ptr)->active_tc.PC |
           !!(((CPUMIPSState *)uc->cpu->env_ptr)->hflags & (MIPS_HFLAG_M16));
}

/* A PC written through the API. The branch whose delay slot is next stays
 * pending if the PC does not change: a run that ended there, at an access
 * that failed or at its last address, goes on with it. Any other PC starts
 * a new instruction stream, with no branch pending. UC is NULL for a
 * context. */
static void write_pc(CPUMIPSState *env, struct uc_struct *uc,
                     target_ulong value)
{
    const uint32_t isa_mode = value & 1 ? MIPS_HFLAG_M16 : 0;
    const struct uc_outer_code *outer = uc ? uc_outer_insn(uc) : NULL;
    const target_ulong pc = value & ~(target_ulong)1;

    if (env->active_tc.PC == pc && (env->hflags & MIPS_HFLAG_M16) == isa_mode) {
        return;
    }
    env->active_tc.PC = pc;
    env->hflags &= ~(MIPS_HFLAG_BMASK | MIPS_HFLAG_M16);
    env->hflags |= isa_mode;
    if (outer && (target_ulong)outer->pc == value) {
        uc_block_state(env, uc->outer.block_state, true);
    }
}

/* The mode has the instruction set that the CPU is in. nanoMIPS cores have only
 * that one. */
static uc_err mips_query(struct uc_struct *uc, uc_query_type type,
                         size_t *result)
{
    const CPUMIPSState *env = uc->cpu->env_ptr;

    if (type != UC_QUERY_MODE) {
        return UC_ERR_ARG;
    }
    *result = uc->mode;
    if ((env->hflags & MIPS_HFLAG_M16) && !(env->insn_flags & ISA_NANOMIPS32)) {
        *result |= UC_MODE_MICRO;
    }
    return UC_ERR_OK;
}

static void mips_release(void *ctx)
{
    TCGContext *tcg_ctx = (TCGContext *)ctx;
    MIPSCPU *cpu = (MIPSCPU *)tcg_ctx->uc->cpu;

    release_common(ctx);

    g_free(cpu->env.mvp);
    g_free(cpu->env.tlb);
}

static void reg_reset(struct uc_struct *uc)
{
    CPUArchState *env;
    (void)uc;
    env = uc->cpu->env_ptr;
    memset(env->active_tc.gpr, 0, sizeof(env->active_tc.gpr));

    env->active_tc.PC = 0;
}

/* The DSPControl fields the register API names, as the DSP helpers lay
 * them out: their position and width. */
static bool dsp_control_field(unsigned int regid, unsigned *shift,
                              unsigned *width)
{
    switch (regid) {
    case UC_MIPS_REG_DSPPOS:
        *shift = 0;
#ifdef TARGET_MIPS64
        *width = 7;
#else
        *width = 6;
#endif
        return true;
    case UC_MIPS_REG_DSPSCOUNT:
        *shift = 7;
        *width = 6;
        return true;
    case UC_MIPS_REG_DSPCARRY:
        *shift = 13;
        *width = 1;
        return true;
    case UC_MIPS_REG_DSPEFI:
        *shift = 14;
        *width = 1;
        return true;
    case UC_MIPS_REG_DSPOUTFLAG:
        *shift = 16;
        *width = 8;
        return true;
    case UC_MIPS_REG_DSPOUTFLAG16_19:
        *shift = 16;
        *width = 4;
        return true;
    case UC_MIPS_REG_DSPOUTFLAG20:
    case UC_MIPS_REG_DSPOUTFLAG21:
    case UC_MIPS_REG_DSPOUTFLAG22:
    case UC_MIPS_REG_DSPOUTFLAG23:
        *shift = 20 + (regid - UC_MIPS_REG_DSPOUTFLAG20);
        *width = 1;
        return true;
    case UC_MIPS_REG_DSPCCOND:
        *shift = 24;
#ifdef TARGET_MIPS64
        *width = 8;
#else
        *width = 4;
#endif
        return true;
    }
    return false;
}

DEFAULT_VISIBILITY
uc_err reg_read(void *_env, int mode, unsigned int regid, void *value,
                size_t *size)
{
    CPUMIPSState *env = _env;
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_MIPS_REG_0 && regid <= UC_MIPS_REG_31) {
        return uc_read_gpr_with_zero(env->active_tc.gpr, regid - UC_MIPS_REG_0,
                                     value, size);
    } else if (regid >= UC_MIPS_REG_W0 && regid <= UC_MIPS_REG_W31) {
        /* The low half is the FPR of the same number. */
        const wr_t *w = &env->active_fpu.fpr[regid - UC_MIPS_REG_W0].wr;
        CHECK_REG_TYPE(uint64_t[2]);
        memcpy(value, w->d, sizeof(w->d));
    } else {
        switch (regid) {
        default:
            break;
        case UC_MIPS_REG_HI:
            CHECK_REG_TYPE(target_ulong);
            uc_store_reg_word(value, env->active_tc.HI[0]);
            break;
        case UC_MIPS_REG_LO:
            CHECK_REG_TYPE(target_ulong);
            uc_store_reg_word(value, env->active_tc.LO[0]);
            break;
        case UC_MIPS_REG_AC0:
        case UC_MIPS_REG_AC1:
        case UC_MIPS_REG_AC2:
        case UC_MIPS_REG_AC3: {
            /* A DSP accumulator: its LO, then its HI. */
            int n = regid - UC_MIPS_REG_AC0;
            CHECK_REG_TYPE(target_ulong[2]);
            uc_store_reg_word(value, env->active_tc.LO[n]);
            uc_store_reg_word((uint8_t *)value + sizeof(target_ulong),
                              env->active_tc.HI[n]);
            break;
        }
        case UC_MIPS_REG_DSPCCOND:
        case UC_MIPS_REG_DSPCARRY:
        case UC_MIPS_REG_DSPEFI:
        case UC_MIPS_REG_DSPOUTFLAG:
        case UC_MIPS_REG_DSPOUTFLAG16_19:
        case UC_MIPS_REG_DSPOUTFLAG20:
        case UC_MIPS_REG_DSPOUTFLAG21:
        case UC_MIPS_REG_DSPOUTFLAG22:
        case UC_MIPS_REG_DSPOUTFLAG23:
        case UC_MIPS_REG_DSPPOS:
        case UC_MIPS_REG_DSPSCOUNT: {
            unsigned shift, width;
            dsp_control_field(regid, &shift, &width);
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, (env->active_tc.DSPControl >> shift) &
                                ((1u << width) - 1));
            break;
        }
        case UC_MIPS_REG_PC:
            CHECK_REG_TYPE(target_ulong);
            uc_store_reg_word(value, env->active_tc.PC);
            break;
        case UC_MIPS_REG_CP0_CONFIG3:
            CHECK_REG_TYPE(target_ulong);
            uc_store_reg_word(value, env->CP0_Config3);
            break;
        case UC_MIPS_REG_CP0_STATUS:
            CHECK_REG_TYPE(target_ulong);
            uc_store_reg_word(value, env->CP0_Status);
            break;
        case UC_MIPS_REG_CP0_USERLOCAL:
            CHECK_REG_TYPE(target_ulong);
            uc_store_reg_word(value, env->active_tc.CP0_UserLocal);
            break;
        case UC_MIPS_REG_F0:
        case UC_MIPS_REG_F1:
        case UC_MIPS_REG_F2:
        case UC_MIPS_REG_F3:
        case UC_MIPS_REG_F4:
        case UC_MIPS_REG_F5:
        case UC_MIPS_REG_F6:
        case UC_MIPS_REG_F7:
        case UC_MIPS_REG_F8:
        case UC_MIPS_REG_F9:
        case UC_MIPS_REG_F10:
        case UC_MIPS_REG_F11:
        case UC_MIPS_REG_F12:
        case UC_MIPS_REG_F13:
        case UC_MIPS_REG_F14:
        case UC_MIPS_REG_F15:
        case UC_MIPS_REG_F16:
        case UC_MIPS_REG_F17:
        case UC_MIPS_REG_F18:
        case UC_MIPS_REG_F19:
        case UC_MIPS_REG_F20:
        case UC_MIPS_REG_F21:
        case UC_MIPS_REG_F22:
        case UC_MIPS_REG_F23:
        case UC_MIPS_REG_F24:
        case UC_MIPS_REG_F25:
        case UC_MIPS_REG_F26:
        case UC_MIPS_REG_F27:
        case UC_MIPS_REG_F28:
        case UC_MIPS_REG_F29:
        case UC_MIPS_REG_F30:
        case UC_MIPS_REG_F31:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->active_fpu.fpr[regid - UC_MIPS_REG_F0].d);
            break;
        case UC_MIPS_REG_FIR:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, env->active_fpu.fcr0);
            break;
        case UC_MIPS_REG_FCSR:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, env->active_fpu.fcr31);
            break;
        case UC_MIPS_REG_MSACSR:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, env->active_tc.msacsr & MSACSR_MASK);
            break;
        }
    }

    CHECK_RET_DEPRECATE(ret, regid);
    return ret;
}

DEFAULT_VISIBILITY
uc_err reg_write(void *_env, int mode, unsigned int regid, const void *value,
                 size_t *size, int *setpc)
{
    CPUMIPSState *env = _env;
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_MIPS_REG_0 && regid <= UC_MIPS_REG_31) {
        return uc_write_gpr_with_zero(env->active_tc.gpr, regid - UC_MIPS_REG_0,
                                      value, size);
    } else if (regid >= UC_MIPS_REG_W0 && regid <= UC_MIPS_REG_W31) {
        wr_t *w = &env->active_fpu.fpr[regid - UC_MIPS_REG_W0].wr;
        CHECK_REG_TYPE(uint64_t[2]);
        memcpy(w->d, value, sizeof(w->d));
    } else {
        switch (regid) {
        default:
            break;
        case UC_MIPS_REG_HI:
            CHECK_REG_TYPE(target_ulong);
            env->active_tc.HI[0] = uc_load_reg_word(value);
            break;
        case UC_MIPS_REG_LO:
            CHECK_REG_TYPE(target_ulong);
            env->active_tc.LO[0] = uc_load_reg_word(value);
            break;
        case UC_MIPS_REG_AC0:
        case UC_MIPS_REG_AC1:
        case UC_MIPS_REG_AC2:
        case UC_MIPS_REG_AC3: {
            int n = regid - UC_MIPS_REG_AC0;
            CHECK_REG_TYPE(target_ulong[2]);
            env->active_tc.LO[n] = uc_load_reg_word(value);
            env->active_tc.HI[n] =
                uc_load_reg_word((const uint8_t *)value + sizeof(target_ulong));
            break;
        }
        case UC_MIPS_REG_DSPCCOND:
        case UC_MIPS_REG_DSPCARRY:
        case UC_MIPS_REG_DSPEFI:
        case UC_MIPS_REG_DSPOUTFLAG:
        case UC_MIPS_REG_DSPOUTFLAG16_19:
        case UC_MIPS_REG_DSPOUTFLAG20:
        case UC_MIPS_REG_DSPOUTFLAG21:
        case UC_MIPS_REG_DSPOUTFLAG22:
        case UC_MIPS_REG_DSPOUTFLAG23:
        case UC_MIPS_REG_DSPPOS:
        case UC_MIPS_REG_DSPSCOUNT: {
            unsigned shift, width;
            target_ulong mask;
            dsp_control_field(regid, &shift, &width);
            CHECK_REG_TYPE(uint32_t);
            /* Bits beyond the field are dropped, as WRDSP drops them. */
            mask = (target_ulong)((1u << width) - 1) << shift;
            env->active_tc.DSPControl =
                (env->active_tc.DSPControl & ~mask) |
                (((target_ulong)ldl_he_p(value) << shift) & mask);
            break;
        }
        case UC_MIPS_REG_PC:
            CHECK_REG_TYPE(target_ulong);
            write_pc(env, mode & UC_MODE_CONTEXT_REGS ? NULL : env->uc,
                     uc_load_reg_word(value));
            *setpc = 1;
            break;
        case UC_MIPS_REG_CP0_CONFIG3:
            CHECK_REG_TYPE(target_ulong);
            env->CP0_Config3 = uc_load_reg_word(value);
            break;
        case UC_MIPS_REG_CP0_STATUS: {
            target_ulong status;

            // TODO: ALL CP0 REGS
            // https://s3-eu-west-1.amazonaws.com/downloads-mips/documents/MD00090-2B-MIPS32PRA-AFP-06.02.pdf
            // https://s3-eu-west-1.amazonaws.com/downloads-mips/documents/MD00582-2B-microMIPS32-AFP-05.04.pdf
            CHECK_REG_TYPE(target_ulong);
            status = uc_load_reg_word(value);
            if (!(mode & UC_MODE_CONTEXT_REGS) &&
                ((env->CP0_Status ^ status) & STATUS_SEGMENTS)) {
                tlb_flush(env_cpu(env));
            }
            env->CP0_Status = status;
            compute_hflags(env);
            break;
        }
        case UC_MIPS_REG_CP0_USERLOCAL:
            CHECK_REG_TYPE(target_ulong);
            env->active_tc.CP0_UserLocal = uc_load_reg_word(value);
            break;
        case UC_MIPS_REG_F0:
        case UC_MIPS_REG_F1:
        case UC_MIPS_REG_F2:
        case UC_MIPS_REG_F3:
        case UC_MIPS_REG_F4:
        case UC_MIPS_REG_F5:
        case UC_MIPS_REG_F6:
        case UC_MIPS_REG_F7:
        case UC_MIPS_REG_F8:
        case UC_MIPS_REG_F9:
        case UC_MIPS_REG_F10:
        case UC_MIPS_REG_F11:
        case UC_MIPS_REG_F12:
        case UC_MIPS_REG_F13:
        case UC_MIPS_REG_F14:
        case UC_MIPS_REG_F15:
        case UC_MIPS_REG_F16:
        case UC_MIPS_REG_F17:
        case UC_MIPS_REG_F18:
        case UC_MIPS_REG_F19:
        case UC_MIPS_REG_F20:
        case UC_MIPS_REG_F21:
        case UC_MIPS_REG_F22:
        case UC_MIPS_REG_F23:
        case UC_MIPS_REG_F24:
        case UC_MIPS_REG_F25:
        case UC_MIPS_REG_F26:
        case UC_MIPS_REG_F27:
        case UC_MIPS_REG_F28:
        case UC_MIPS_REG_F29:
        case UC_MIPS_REG_F30:
        case UC_MIPS_REG_F31:
            CHECK_REG_TYPE(uint64_t);
            env->active_fpu.fpr[regid - UC_MIPS_REG_F0].d = ldq_he_p(value);
            break;
        case UC_MIPS_REG_FCSR: {
            CHECK_REG_TYPE(uint32_t);
            uint32_t arg1 = ldl_he_p(value);
            uint32_t original = env->active_fpu.fcr31;
            env->active_fpu.fcr31 =
                (arg1 & env->active_fpu.fcr31_rw_bitmask) |
                (env->active_fpu.fcr31 & ~(env->active_fpu.fcr31_rw_bitmask));
            if ((GET_FP_ENABLE(env->active_fpu.fcr31) | 0x20) &
                GET_FP_CAUSE(env->active_fpu.fcr31)) {
                env->active_fpu.fcr31 = original;
                ret = UC_ERR_EXCEPTION;
            } else {
                restore_fp_status(env);
                set_float_exception_flags(0, &env->active_fpu.fp_status);
            }
            break;
        }
        case UC_MIPS_REG_MSACSR: {
            CHECK_REG_TYPE(uint32_t);
            uint32_t msacsr = ldl_he_p(value) & MSACSR_MASK;
            /* A cause that is enabled, or unimplemented operation, would
             * raise an MSA floating-point exception, as for FCSR. */
            if ((GET_FP_ENABLE(msacsr) | FP_UNIMPLEMENTED) &
                GET_FP_CAUSE(msacsr)) {
                ret = UC_ERR_EXCEPTION;
            } else {
                env->active_tc.msacsr = msacsr;
                restore_msa_fp_status(env);
                set_float_exception_flags(0, &env->active_tc.msa_fp_status);
            }
            break;
        }
        }
    }

    CHECK_RET_DEPRECATE(ret, regid);
    return ret;
}

static int mips_cpus_init(struct uc_struct *uc, const char *cpu_model)
{
    MIPSCPU *cpu;

    cpu = cpu_mips_init(uc);
    if (cpu == NULL) {
        return -1;
    }

    return 0;
}

/* On CPUs without MT the inactive TCs can stay zero for the whole run.
 * Copy them on the first save and whenever either image may contain data.
 * A context can move between CPUs, so check both images on each copy. */
static inline void context_copy(CPUMIPSState *to, const CPUMIPSState *from,
                                size_t size, bool initialized)
{
    const size_t before = offsetof(CPUMIPSState, tcs);
    const size_t after = before + sizeof(from->tcs);

    if (!initialized || !from->tcs_zero || !to->tcs_zero) {
        memcpy(to, from, size);
        return;
    }
    memmove(to, from, before);
    memcpy((char *)to + after, (const char *)from + after, size - after);
}

static uc_err context_save(struct uc_struct *uc, uc_context *context)
{
    context_copy((CPUMIPSState *)context->data, uc->cpu->env_ptr,
                 context->context_size, context->cleared);
    context->cleared = true;
    return UC_ERR_OK;
}

static uc_err context_restore(struct uc_struct *uc, uc_context *context)
{
    CPUMIPSState *env = uc->cpu->env_ptr;
    const CPUMIPSState *saved = (const CPUMIPSState *)context->data;
    bool same;

    same = !((env->CP0_EntryHi ^ saved->CP0_EntryHi) &
             env->CP0_EntryHi_ASID_mask) &&
           !((env->CP0_Status ^ saved->CP0_Status) & STATUS_SEGMENTS) &&
           UC_SAME_FIELD(env, saved, CP0_MemoryMapID) &&
           UC_SAME_FIELD(env, saved, CP0_Config5) &&
           UC_SAME_FIELD(env, saved, CP0_SegCtl0) &&
           UC_SAME_FIELD(env, saved, CP0_SegCtl1) &&
           UC_SAME_FIELD(env, saved, CP0_SegCtl2) &&
           UC_SAME_FIELD(env, saved, SEGMask) &&
           UC_SAME_FIELD(env, saved, PAMask);
    context_copy(env, saved, context->context_size, true);
    if (!same) {
        tlb_flush(uc->cpu);
    }
    return UC_ERR_OK;
}

DEFAULT_VISIBILITY
void uc_init(struct uc_struct *uc)
{
    uc->reg_read = reg_read;
    uc->reg_write = reg_write;
    uc->reg_reset = reg_reset;
    uc->release = mips_release;
    uc->query = mips_query;
    uc->set_pc = mips_set_pc;
    uc->get_pc = mips_get_pc;
    uc->cpus_init = mips_cpus_init;
    uc->cpu_context_size = offsetof(CPUMIPSState, end_reset_fields);
    uc->context_save = context_save;
    uc->context_restore = context_restore;
    uc_common_init(uc);
}
