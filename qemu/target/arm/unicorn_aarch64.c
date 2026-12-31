/* Modified by NeverD contributors, 2026-12-31: live register batches. */
/* Modified by NeverD contributors, 2026-12-31: AArch64 register reads. */
/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-22: PSTATE writes and
 * coprocessor registers the register API cannot access.
 * Modified by NeverD contributors, 2026-12-23: register access in a context
 * keeps to its state.
 * Modified by NeverD contributors, 2026-12-26: writes of CPACR_EL1 and of the
 * debug registers.
 * Modified by NeverD contributors, 2026-12-27: AArch64 batch reads; what the
 * TLB has of other tables goes when the registers of a translation change.
 * Modified by NeverD contributors, 2026-12-28: live register batches.
 * Modified by NeverD contributors, 2026-12-27: system registers are looked up
 * by the CPU.
 * Modified by NeverD contributors, 2026-12-30: packed register values and
 * live AArch64 register writes and reads, including CPACR_EL1 width. */

/* Modified by NeverD contributors, 2026-12-31:
 * skip unused SVE state and empty breakpoint lists on context transfers. */
#include "qemu/typedefs.h"
#include "unicorn/unicorn.h"
#include "sysemu/cpus.h"
#include "cpu.h"
#include "internals.h"
#include "kvm-consts.h"
#include "unicorn_common.h"
#include "uc_priv.h"
#include "unicorn.h"
#include "unicorn_cp_reg.h"

ARMCPU *cpu_aarch64_init(struct uc_struct *uc);

static void arm64_set_pc(struct uc_struct *uc, uint64_t address)
{
    ((CPUARMState *)uc->cpu->env_ptr)->pc = address;
}

static uint64_t arm64_get_pc(struct uc_struct *uc)
{
    return ((CPUARMState *)uc->cpu->env_ptr)->pc;
}

static void arm64_release(void *ctx)
{
    TCGContext *tcg_ctx = (TCGContext *)ctx;
    ARMCPU *cpu = (ARMCPU *)tcg_ctx->uc->cpu;
    ARMELChangeHook *entry, *next;
    CPUARMState *env = &cpu->env;
    uint32_t nr;

    release_common(ctx);

    QLIST_FOREACH_SAFE(entry, &cpu->pre_el_change_hooks, node, next)
    {
        QLIST_SAFE_REMOVE(entry, node);
        g_free(entry);
    }
    QLIST_FOREACH_SAFE(entry, &cpu->el_change_hooks, node, next)
    {
        QLIST_SAFE_REMOVE(entry, node);
        g_free(entry);
    }

    if (arm_feature(env, ARM_FEATURE_PMSA) &&
        arm_feature(env, ARM_FEATURE_V7)) {
        nr = cpu->pmsav7_dregion;
        if (nr) {
            if (arm_feature(env, ARM_FEATURE_V8)) {
                g_free(env->pmsav8.rbar[M_REG_NS]);
                g_free(env->pmsav8.rlar[M_REG_NS]);
                if (arm_feature(env, ARM_FEATURE_M_SECURITY)) {
                    g_free(env->pmsav8.rbar[M_REG_S]);
                    g_free(env->pmsav8.rlar[M_REG_S]);
                }
            } else {
                g_free(env->pmsav7.drbar);
                g_free(env->pmsav7.drsr);
                g_free(env->pmsav7.dracr);
            }
        }
    }
    if (arm_feature(env, ARM_FEATURE_M_SECURITY)) {
        nr = cpu->sau_sregion;
        if (nr) {
            g_free(env->sau.rbar);
            g_free(env->sau.rlar);
        }
    }

    g_free(cpu->cpreg_indexes);
    g_free(cpu->cpreg_values);
    g_free(cpu->cpreg_vmstate_indexes);
    g_free(cpu->cpreg_vmstate_values);
    free_arm_cp_regs(cpu);
}

static void reg_reset(struct uc_struct *uc)
{
    CPUArchState *env = uc->cpu->env_ptr;
    memset(env->xregs, 0, sizeof(env->xregs));

    env->pc = 0;
}

static uc_err read_cp_reg(CPUARMState *env, uc_arm64_cp_reg *cp)
{
    ARMCPU *cpu;
    const ARMCPRegInfo *ri;

    // A context has no cp_regs to look the register up in.
    if (!env->uc) {
        return UC_ERR_ARG;
    }

    cpu = ARM_CPU(env->uc->cpu);
    ri = get_arm_cp_reginfo(cpu, ENCODE_AA64_CP_REG(CP_REG_ARM64_SYSREG_CP,
                                                    cp->crn, cp->crm, cp->op0,
                                                    cp->op1, cp->op2));

    if (!ri) {
        return UC_ERR_ARG;
    }

    /* The translator computes these two from the processor state. */
    switch (uc_arm_cp_reg_special(ri)) {
    case ARM_CP_NZCV:
        cp->val = pstate_read(env) & PSTATE_NZCV;
        return UC_ERR_OK;
    case ARM_CP_CURRENTEL:
        cp->val = arm_current_el(env) << 2;
        return UC_ERR_OK;
    default:
        break;
    }
    if (!uc_arm_cp_reg_readable(ri)) {
        return UC_ERR_ARG;
    }

    cp->val = read_raw_cp_reg(env, ri);

    return UC_ERR_OK;
}

static uc_err write_cp_reg(CPUARMState *env, uc_arm64_cp_reg *cp)
{
    ARMCPU *cpu;
    const ARMCPRegInfo *ri;

    // A context has no cp_regs to look the register up in.
    if (!env->uc) {
        return UC_ERR_ARG;
    }

    cpu = ARM_CPU(env->uc->cpu);
    ri = get_arm_cp_reginfo(cpu, ENCODE_AA64_CP_REG(CP_REG_ARM64_SYSREG_CP,
                                                    cp->crn, cp->crm, cp->op0,
                                                    cp->op1, cp->op2));

    if (!ri) {
        return UC_ERR_ARG;
    }

    if (uc_arm_cp_reg_special(ri) == ARM_CP_NZCV) {
        cpsr_write(env, cp->val, CPSR_NZCV, CPSRWriteRaw);
        return UC_ERR_OK;
    }
    /* Writing a constant its own value changes nothing; another fails. */
    if (ri->type & ARM_CP_CONST) {
        return cp->val == ri->resetvalue ? UC_ERR_OK : UC_ERR_ARG;
    }
    if (!uc_arm_cp_reg_writable(ri)) {
        return UC_ERR_ARG;
    }

    uc_arm_cp_reg_write(env, ri, cp->val);
    return UC_ERR_OK;
}

/* Limit the aligned copy of the system register descriptor to CP accesses.
 * A read replaces only the value, preserving selectors and padding. */
static QEMU_NOINLINE uc_err read_cp_buffer(CPUARMState *env, void *value)
{
    uc_arm64_cp_reg cp;
    uc_err ret;

    memcpy(&cp, value, sizeof(cp));
    ret = read_cp_reg(env, &cp);
    if (ret == UC_ERR_OK) {
        stq_he_p((uint8_t *)value + offsetof(uc_arm64_cp_reg, val), cp.val);
    }
    return ret;
}

static QEMU_NOINLINE uc_err write_cp_buffer(CPUARMState *env, const void *value)
{
    uc_arm64_cp_reg cp;

    memcpy(&cp, value, sizeof(cp));
    return write_cp_reg(env, &cp);
}

/* A context holds the CPU state alone, without the CPU's ID registers and
 * coprocessor table. In it, the FPCR and FPSR writes, whose helper reads the
 * ID registers, and the coprocessor registers, which reads look up too, are
 * refused. The hflags a PSTATE write changes are rebuilt when the context is
 * restored. */
static bool arm64_context_refuses(unsigned int regid, bool write)
{
    switch (regid) {
    case UC_ARM64_REG_CP_REG:
        return true;
    case UC_ARM64_REG_FPCR:
    case UC_ARM64_REG_FPSR:
        return write;
    default:
        return false;
    }
}

/* Q and V name the same vectors. Subtract in unsigned arithmetic so
 * every other register gives an index outside the vector range. */
static inline unsigned int arm64_vector_index(unsigned int regid)
{
    unsigned int q = regid - UC_ARM64_REG_Q0;

    return q <= UC_ARM64_REG_Q31 - UC_ARM64_REG_Q0 ? q
                                                   : regid - UC_ARM64_REG_V0;
}

/* Callers may pack register values at any byte offset. Use host byte order
 * for each scalar and keep both halves of a vector in register order. */
static inline QEMU_ALWAYS_INLINE uc_err arm64_read_value(CPUARMState *env,
                                                         unsigned int regid,
                                                         void *value,
                                                         size_t *size)
{
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_ARM64_REG_V0 && regid <= UC_ARM64_REG_V31) {
        regid += UC_ARM64_REG_Q0 - UC_ARM64_REG_V0;
    }
    if (regid >= UC_ARM64_REG_X0 && regid <= UC_ARM64_REG_X28) {
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->xregs[regid - UC_ARM64_REG_X0]);
    } else if (regid >= UC_ARM64_REG_Q0 && regid <= UC_ARM64_REG_Q31) {
        CHECK_REG_TYPE(float64[2]);
        memcpy(value, env->vfp.zregs[regid - UC_ARM64_REG_Q0].d,
               sizeof(float64[2]));
    } else if (regid == UC_ARM64_REG_X29 || regid == UC_ARM64_REG_X30) {
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->xregs[regid == UC_ARM64_REG_X29 ? 29 : 30]);
    } else if (regid >= UC_ARM64_REG_W0 && regid <= UC_ARM64_REG_W30) {
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, READ_DWORD(env->xregs[regid - UC_ARM64_REG_W0]));
    } else if (regid >= UC_ARM64_REG_D0 && regid <= UC_ARM64_REG_D31) {
        CHECK_REG_TYPE(float64);
        stq_he_p(value, env->vfp.zregs[regid - UC_ARM64_REG_D0].d[0]);
    } else if (regid >= UC_ARM64_REG_S0 && regid <= UC_ARM64_REG_S31) {
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value,
                 READ_DWORD(env->vfp.zregs[regid - UC_ARM64_REG_S0].d[0]));
    } else if (regid >= UC_ARM64_REG_H0 && regid <= UC_ARM64_REG_H31) {
        CHECK_REG_TYPE(int16_t);
        stw_he_p(value,
                 READ_WORD(env->vfp.zregs[regid - UC_ARM64_REG_H0].d[0]));
    } else if (regid >= UC_ARM64_REG_B0 && regid <= UC_ARM64_REG_B31) {
        CHECK_REG_TYPE(int8_t);
        stb_p(value, READ_BYTE_L(env->vfp.zregs[regid - UC_ARM64_REG_B0].d[0]));
    } else if (regid >= UC_ARM64_REG_ELR_EL0 && regid <= UC_ARM64_REG_ELR_EL3) {
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->elr_el[regid - UC_ARM64_REG_ELR_EL0]);
    } else if (regid >= UC_ARM64_REG_SP_EL0 && regid <= UC_ARM64_REG_SP_EL3) {
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->sp_el[regid - UC_ARM64_REG_SP_EL0]);
    } else if (regid >= UC_ARM64_REG_ESR_EL0 && regid <= UC_ARM64_REG_ESR_EL3) {
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->cp15.esr_el[regid - UC_ARM64_REG_ESR_EL0]);
    } else if (regid >= UC_ARM64_REG_FAR_EL0 && regid <= UC_ARM64_REG_FAR_EL3) {
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->cp15.far_el[regid - UC_ARM64_REG_FAR_EL0]);
    } else if (regid >= UC_ARM64_REG_VBAR_EL0 &&
               regid <= UC_ARM64_REG_VBAR_EL3) {
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->cp15.vbar_el[regid - UC_ARM64_REG_VBAR_EL0]);
    } else {
        switch (regid) {
        default:
            break;
        case UC_ARM64_REG_CPACR_EL1:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, env->cp15.cpacr_el1);
            break;
        case UC_ARM64_REG_TPIDR_EL0:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->cp15.tpidr_el[0]);
            break;
        case UC_ARM64_REG_TPIDRRO_EL0:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->cp15.tpidrro_el[0]);
            break;
        case UC_ARM64_REG_TPIDR_EL1:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->cp15.tpidr_el[1]);
            break;
        case UC_ARM64_REG_PC:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->pc);
            break;
        case UC_ARM64_REG_WSP:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, READ_DWORD(env->xregs[31]));
            break;
        case UC_ARM64_REG_SP:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->xregs[31]);
            break;
        case UC_ARM64_REG_NZCV:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, cpsr_read(env) & CPSR_NZCV);
            break;
        case UC_ARM64_REG_PSTATE:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, pstate_read(env));
            break;
        case UC_ARM64_REG_TTBR0_EL1:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->cp15.ttbr0_el[1]);
            break;
        case UC_ARM64_REG_TTBR1_EL1:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->cp15.ttbr1_el[1]);
            break;
        case UC_ARM64_REG_PAR_EL1:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->cp15.par_el[1]);
            break;
        case UC_ARM64_REG_MAIR_EL1:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->cp15.mair_el[1]);
            break;
        case UC_ARM64_REG_CP_REG:
            CHECK_REG_TYPE(uc_arm64_cp_reg);
            ret = read_cp_buffer(env, value);
            break;
        case UC_ARM64_REG_FPCR:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, vfp_get_fpcr(env));
            break;
        case UC_ARM64_REG_FPSR:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, vfp_get_fpsr(env));
            break;
        case UC_ARM64_REG_XZR:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, 0);
            break;
        case UC_ARM64_REG_WZR:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, 0);
            break;
        }
    }

    CHECK_RET_DEPRECATE(ret, regid);
    return ret;
}

DEFAULT_VISIBILITY
uc_err reg_read(void *env, int mode, unsigned int regid, void *value,
                size_t *size)
{
    if ((mode & UC_MODE_CONTEXT_REGS) && arm64_context_refuses(regid, false)) {
        return UC_ERR_ARG;
    }
    return arm64_read_value(env, regid, value, size);
}

static inline QEMU_ALWAYS_INLINE uc_err
arm64_write_value(CPUARMState *env, int mode, unsigned int regid,
                  const void *value, size_t *size, int *setpc)
{
    uc_err ret = UC_ERR_ARG;
    bool in_context = mode & UC_MODE_CONTEXT_REGS;

    if (in_context && arm64_context_refuses(regid, true)) {
        return UC_ERR_ARG;
    }

    if (regid >= UC_ARM64_REG_X0 && regid <= UC_ARM64_REG_X28) {
        CHECK_REG_TYPE(uint64_t);
        env->xregs[regid - UC_ARM64_REG_X0] = ldq_he_p(value);
        return ret;
    }

    unsigned int index = arm64_vector_index(regid);
    if (index <= UC_ARM64_REG_Q31 - UC_ARM64_REG_Q0) {
        CHECK_REG_TYPE(float64[2]);
        memcpy(env->vfp.zregs[index].d, value, sizeof(float64[2]));
    } else if (regid >= UC_ARM64_REG_W0 && regid <= UC_ARM64_REG_W30) {
        CHECK_REG_TYPE(uint32_t);
        WRITE_DWORD(env->xregs[regid - UC_ARM64_REG_W0], ldl_he_p(value));
    } else if (regid >= UC_ARM64_REG_D0 && regid <= UC_ARM64_REG_D31) {
        CHECK_REG_TYPE(float64);
        env->vfp.zregs[regid - UC_ARM64_REG_D0].d[0] = ldq_he_p(value);
    } else if (regid >= UC_ARM64_REG_S0 && regid <= UC_ARM64_REG_S31) {
        CHECK_REG_TYPE(int32_t);
        WRITE_DWORD(env->vfp.zregs[regid - UC_ARM64_REG_S0].d[0],
                    ldl_he_p(value));
    } else if (regid >= UC_ARM64_REG_H0 && regid <= UC_ARM64_REG_H31) {
        CHECK_REG_TYPE(int16_t);
        WRITE_WORD(env->vfp.zregs[regid - UC_ARM64_REG_H0].d[0],
                   lduw_he_p(value));
    } else if (regid >= UC_ARM64_REG_B0 && regid <= UC_ARM64_REG_B31) {
        CHECK_REG_TYPE(int8_t);
        WRITE_BYTE_L(env->vfp.zregs[regid - UC_ARM64_REG_B0].d[0],
                     ldub_p(value));
    } else if (regid >= UC_ARM64_REG_ELR_EL0 && regid <= UC_ARM64_REG_ELR_EL3) {
        CHECK_REG_TYPE(uint64_t);
        env->elr_el[regid - UC_ARM64_REG_ELR_EL0] = ldq_he_p(value);
    } else if (regid >= UC_ARM64_REG_SP_EL0 && regid <= UC_ARM64_REG_SP_EL3) {
        CHECK_REG_TYPE(uint64_t);
        env->sp_el[regid - UC_ARM64_REG_SP_EL0] = ldq_he_p(value);
    } else if (regid >= UC_ARM64_REG_ESR_EL0 && regid <= UC_ARM64_REG_ESR_EL3) {
        CHECK_REG_TYPE(uint64_t);
        env->cp15.esr_el[regid - UC_ARM64_REG_ESR_EL0] = ldq_he_p(value);
    } else if (regid >= UC_ARM64_REG_FAR_EL0 && regid <= UC_ARM64_REG_FAR_EL3) {
        CHECK_REG_TYPE(uint64_t);
        env->cp15.far_el[regid - UC_ARM64_REG_FAR_EL0] = ldq_he_p(value);
    } else if (regid >= UC_ARM64_REG_VBAR_EL0 &&
               regid <= UC_ARM64_REG_VBAR_EL3) {
        CHECK_REG_TYPE(uint64_t);
        env->cp15.vbar_el[regid - UC_ARM64_REG_VBAR_EL0] = ldq_he_p(value);
    } else {
        switch (regid) {
        default:
            break;
        case UC_ARM64_REG_CPACR_EL1:
            CHECK_REG_TYPE(uint32_t);
            env->cp15.cpacr_el1 = (uint32_t)ldl_he_p(value);
            /* Whether SVE instructions trap is cached. */
            if (!in_context) {
                arm_rebuild_hflags(env);
            }
            break;
        case UC_ARM64_REG_TPIDR_EL0:
            CHECK_REG_TYPE(uint64_t);
            env->cp15.tpidr_el[0] = ldq_he_p(value);
            break;
        case UC_ARM64_REG_TPIDRRO_EL0:
            CHECK_REG_TYPE(uint64_t);
            env->cp15.tpidrro_el[0] = ldq_he_p(value);
            break;
        case UC_ARM64_REG_TPIDR_EL1:
            CHECK_REG_TYPE(uint64_t);
            env->cp15.tpidr_el[1] = ldq_he_p(value);
            break;
        case UC_ARM64_REG_X29:
            CHECK_REG_TYPE(uint64_t);
            env->xregs[29] = ldq_he_p(value);
            break;
        case UC_ARM64_REG_X30:
            CHECK_REG_TYPE(uint64_t);
            env->xregs[30] = ldq_he_p(value);
            break;
        case UC_ARM64_REG_PC:
            CHECK_REG_TYPE(uint64_t);
            env->pc = ldq_he_p(value);
            *setpc = 1;
            break;
        case UC_ARM64_REG_WSP:
            CHECK_REG_TYPE(uint32_t);
            WRITE_DWORD(env->xregs[31], ldl_he_p(value));
            break;
        case UC_ARM64_REG_SP:
            CHECK_REG_TYPE(uint64_t);
            env->xregs[31] = ldq_he_p(value);
            break;
        case UC_ARM64_REG_NZCV:
            CHECK_REG_TYPE(uint32_t);
            cpsr_write(env, ldl_he_p(value), CPSR_NZCV, CPSRWriteRaw);
            break;
        case UC_ARM64_REG_PSTATE:
            CHECK_REG_TYPE(uint32_t);
            pstate_write(env, ldl_he_p(value));
            /* The exception level and stack selection are cached. */
            if (!in_context) {
                arm_rebuild_hflags(env);
            }
            break;
        case UC_ARM64_REG_TTBR0_EL1:
            CHECK_REG_TYPE(uint64_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->cp15.ttbr0_el[1],
                                     ldq_he_p(value));
            break;
        case UC_ARM64_REG_TTBR1_EL1:
            CHECK_REG_TYPE(uint64_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->cp15.ttbr1_el[1],
                                     ldq_he_p(value));
            break;
        case UC_ARM64_REG_PAR_EL1:
            CHECK_REG_TYPE(uint64_t);
            env->cp15.par_el[1] = ldq_he_p(value);
            break;
        case UC_ARM64_REG_MAIR_EL1:
            CHECK_REG_TYPE(uint64_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->cp15.mair_el[1],
                                     ldq_he_p(value));
            break;
        case UC_ARM64_REG_CP_REG:
            CHECK_REG_TYPE(uc_arm64_cp_reg);
            ret = write_cp_buffer(env, value);
            if (ret == UC_ERR_OK) {
                arm_rebuild_hflags(env);
            }
            break;
        case UC_ARM64_REG_FPCR:
            CHECK_REG_TYPE(uint32_t);
            vfp_set_fpcr(env, ldl_he_p(value));
            break;
        case UC_ARM64_REG_FPSR:
            CHECK_REG_TYPE(uint32_t);
            vfp_set_fpsr(env, ldl_he_p(value));
            break;
        case UC_ARM64_REG_XZR:
            CHECK_REG_TYPE(uint64_t);
            // no-ops actually
            break;
        case UC_ARM64_REG_WZR:
            CHECK_REG_TYPE(uint32_t);
            // no-ops actually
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
    return arm64_write_value(_env, mode, regid, value, size, setpc);
}

/* Saved contexts go through reg_read and reg_write. For live batches
 * the caller fixes the direction and size policy once. Keep the scalar
 * accessors responsible for widths, byte order and side effects. */
static inline QEMU_ALWAYS_INLINE uc_err
arm64_batch(struct uc_struct *uc, const int *regs, void *const *vals,
            const void *const *src, size_t *sizes, int count, bool checked,
            bool write, int *setpc)
{
    CPUARMState *env = uc->cpu->env_ptr;
    int mode = uc->mode & ~UC_MODE_CONTEXT_REGS;
    size_t i = 0;

    if (count <= 0) {
        return UC_ERR_OK;
    }
    while (i < (size_t)count) {
        unsigned int regid = regs[i];

        /* A result can replace a later ID or capacity. A write may
         * read its input from the size array. Advance only on success. */
#define NEXT_FIELD()                                                         \
    do {                                                                     \
        size_t size = SIZE_MAX;                                              \
        size_t *limit = checked ? sizes + i : &size;                         \
        uc_err err;                                                          \
        if (write) {                                                         \
            const void *value = checked ? src[i] : vals[i];                  \
            err = arm64_write_value(env, mode, regid, value, limit, setpc);  \
        } else {                                                             \
            err = arm64_read_value(env, regid, vals[i], limit);              \
        }                                                                    \
        if (err) {                                                           \
            return err;                                                      \
        }                                                                    \
        ++i;                                                                 \
    } while (0)

        /* Recheck the class against each new ID. Constant bounds let the
         * compiler specialize the inlined scalar accessor within a run. */
#define TRANSFER_RUN(match)                                                  \
    if (match) {                                                             \
        do {                                                                 \
            NEXT_FIELD();                                                    \
            if (i >= (size_t)count) {                                        \
                break;                                                       \
            }                                                                \
            regid = regs[i];                                                 \
        } while (match);                                                     \
        continue;                                                            \
    }

        TRANSFER_RUN(regid >= UC_ARM64_REG_X0 && regid <= UC_ARM64_REG_X28)
        TRANSFER_RUN(regid >= UC_ARM64_REG_Q0 && regid <= UC_ARM64_REG_Q31)
        TRANSFER_RUN(regid >= UC_ARM64_REG_V0 && regid <= UC_ARM64_REG_V31)
        TRANSFER_RUN(regid >= UC_ARM64_REG_W0 && regid <= UC_ARM64_REG_W30)
        TRANSFER_RUN(regid >= UC_ARM64_REG_D0 && regid <= UC_ARM64_REG_D31)
        TRANSFER_RUN(regid >= UC_ARM64_REG_S0 && regid <= UC_ARM64_REG_S31)
        TRANSFER_RUN(regid >= UC_ARM64_REG_H0 && regid <= UC_ARM64_REG_H31)
        TRANSFER_RUN(regid >= UC_ARM64_REG_B0 && regid <= UC_ARM64_REG_B31)

        /* X29, X30 and the control registers lie outside the banks above.
         * The scalar accessor also diagnoses unknown IDs in this range. */
        TRANSFER_RUN(regid < UC_ARM64_REG_B0 || regid > UC_ARM64_REG_V31)

        NEXT_FIELD();
#undef TRANSFER_RUN
#undef NEXT_FIELD
    }
    return UC_ERR_OK;
}

uc_err arm64_read_batch(struct uc_struct *uc, const int *regs,
                        void *const *vals, int count)
{
    return arm64_batch(uc, regs, vals, NULL, NULL, count, false, false, NULL);
}

uc_err arm64_write_batch(struct uc_struct *uc, const int *regs,
                         void *const *vals, int count, int *setpc)
{
    return arm64_batch(uc, regs, vals, NULL, NULL, count, false, true, setpc);
}

uc_err arm64_write_batch2(struct uc_struct *uc, const int *regs,
                          const void *const *vals, size_t *sizes, int count,
                          int *setpc)
{
    return arm64_batch(uc, regs, NULL, vals, sizes, count, true, true, setpc);
}

uc_err arm64_write_reg(struct uc_struct *uc, unsigned int regid,
                       const void *value, int *setpc)
{
    size_t size = SIZE_MAX;

    return arm64_write_value(uc->cpu->env_ptr, uc->mode & ~UC_MODE_CONTEXT_REGS,
                             regid, value, &size, setpc);
}

uc_err arm64_read_reg(struct uc_struct *uc, unsigned int regid, void *value)
{
    size_t size = SIZE_MAX;

    return arm64_read_value(uc->cpu->env_ptr, regid, value, &size);
}

uc_err arm64_read_batch2(struct uc_struct *uc, const int *regs,
                         void *const *vals, size_t *sizes, int count)
{
    return arm64_batch(uc, regs, vals, NULL, sizes, count, true, false, NULL);
}

static int arm64_cpus_init(struct uc_struct *uc, const char *cpu_model)
{
    ARMCPU *cpu;

    cpu = cpu_aarch64_init(uc);
    if (cpu == NULL) {
        return -1;
    }

    return 0;
}

static bool arm64_insn_hook_validate(uint32_t insn_enum)
{
    if (insn_enum != UC_ARM64_INS_WFI && insn_enum != UC_ARM64_INS_MRS &&
        insn_enum != UC_ARM64_INS_MSR && insn_enum != UC_ARM64_INS_SYS &&
        insn_enum != UC_ARM64_INS_SYSL) {
        return false;
    }
    return true;
}

uint64_t _uc_pauth_sign(CPUARMState *env, uint64_t ptr, uint64_t diversifier, uint32_t sctlr_bit, ARMPACKey *key, bool data);
uint64_t _uc_pauth_sign_ga(CPUARMState *env, uint64_t ptr, uint64_t diversifier);
uint64_t _uc_pauth_strip(CPUARMState *env, uint64_t ptr, bool data);
bool _uc_pauth_auth(CPUARMState *env, uint64_t ptr, uint64_t diversifier, uint32_t sctlr_bit, ARMPACKey *key, bool data);

static uc_err arm64_pauth_sign(struct uc_struct *uc, uint64_t ptr, int key, uint64_t diversifier, uint64_t *signed_ptr)
{
    CPUArchState *env = uc->cpu->env_ptr;
    switch (key) {
        case UC_ARM64_PAUTH_KEY_IA:
            *signed_ptr = _uc_pauth_sign(env, ptr, diversifier, SCTLR_EnIA, &env->keys.apia, false);
            break;
        case UC_ARM64_PAUTH_KEY_IB:
            *signed_ptr = _uc_pauth_sign(env, ptr, diversifier, SCTLR_EnIB, &env->keys.apib, false);
            break;
        case UC_ARM64_PAUTH_KEY_DA:
            *signed_ptr = _uc_pauth_sign(env, ptr, diversifier, SCTLR_EnDA, &env->keys.apda, true);
            break;
        case UC_ARM64_PAUTH_KEY_DB:
            *signed_ptr = _uc_pauth_sign(env, ptr, diversifier, SCTLR_EnDB, &env->keys.apdb, true);
            break;
        case UC_ARM64_PAUTH_KEY_GA:
            *signed_ptr = _uc_pauth_sign_ga(env, ptr, diversifier);
            break;
        default:
            return UC_ERR_ARG;
    }
    return UC_ERR_OK;
}

static uc_err arm64_pauth_strip(struct uc_struct *uc, uint64_t ptr, int key, uint64_t *stripped_ptr)
{
    CPUArchState *env = uc->cpu->env_ptr;
    switch (key) {
        case UC_ARM64_PAUTH_KEY_IA:
        case UC_ARM64_PAUTH_KEY_IB:
            *stripped_ptr = _uc_pauth_strip(env, ptr, false);
            break;
        case UC_ARM64_PAUTH_KEY_DA:
        case UC_ARM64_PAUTH_KEY_DB:
            *stripped_ptr = _uc_pauth_strip(env, ptr, true);
            break;
        case UC_ARM64_PAUTH_KEY_GA:
        default:
            return UC_ERR_ARG;
    }
    return UC_ERR_OK;
}

// Like for AArch32, copy the top part of CPUARMState that does not contain any
// pointers into the context buffer, and zero-fill the remainder.  The fields
// from pmsav7 onwards only hold state for M-profile and PMSA CPUs, but also
// pointers like cpu_breakpoint, which must not end up in a context.  The zeroed
// env->uc tells reg_read/reg_write that they are accessing a context.
#define CONTEXT_COPYSIZE offsetof(CPUARMState, pmsav7)

static size_t arm64_context_size(struct uc_struct *uc)
{
    return sizeof(CPUARMState);
}

/* Before any SVE code or state has reached the CPU, only the low
 * 128 bits of each Z register can hold data. The first save still
 * initializes the whole image, including predicates and upper lanes. */
static inline void arm64_context_copy(CPUARMState *to, const CPUARMState *from,
                                      bool narrow)
{
    const size_t after = offsetof(CPUARMState, vfp.qc);

    if (!narrow) {
        memcpy(to, from, CONTEXT_COPYSIZE);
        return;
    }
    /* Let libc choose the copy routine for the fixed-size prefix. */
    memmove(to, from, offsetof(CPUARMState, vfp.zregs));
    for (size_t i = 0; i < ARRAY_SIZE(from->vfp.zregs); i++) {
        memcpy(&to->vfp.zregs[i], &from->vfp.zregs[i], 16);
    }
    memcpy((char *)to + after, (const char *)from + after,
           CONTEXT_COPYSIZE - after);
}

static uc_err arm64_context_save(struct uc_struct *uc, uc_context *context)
{
    ARMCPU *cpu = ARM_CPU(uc->cpu);

    arm64_context_copy((CPUARMState *)context->data, &cpu->env,
                       context->cleared && !cpu->sve_state_used);
    context->cleared = !cpu->sve_state_used;
    memset(context->data + CONTEXT_COPYSIZE, 0,
           sizeof(CPUARMState) - CONTEXT_COPYSIZE);
    return UC_ERR_OK;
}

static uc_err arm64_context_restore(struct uc_struct *uc, uc_context *context)
{
    ARMCPU *cpu = ARM_CPU(uc->cpu);
    CPUARMState *env = &cpu->env;
    const bool same =
        uc_arm_same_translation(env, (const CPUARMState *)context->data);

    /* An image from another CPU can carry SVE state even if this CPU
     * has never translated an SVE instruction. */
    if (!context->cleared) {
        cpu->sve_state_used = true;
    }
    arm64_context_copy(env, (const CPUARMState *)context->data,
                       !cpu->sve_state_used);
    if (!same) {
        tlb_flush(uc->cpu);
    }

    uc_arm_restore_breakpoints(cpu);
    /* for context register writes, which leave the hflags */
    arm_rebuild_hflags(env);
    return UC_ERR_OK;
}

static uc_err arm64_pauth_auth(struct uc_struct *uc, uint64_t ptr, int key, uint64_t diversifier, bool *valid)
{
    CPUArchState *env = uc->cpu->env_ptr;
    switch (key) {
        case UC_ARM64_PAUTH_KEY_IA:
            *valid = _uc_pauth_auth(env, ptr, diversifier, SCTLR_EnIA, &env->keys.apia, false);
            break;
        case UC_ARM64_PAUTH_KEY_IB:
            *valid = _uc_pauth_auth(env, ptr, diversifier, SCTLR_EnIB, &env->keys.apib, false);
            break;
        case UC_ARM64_PAUTH_KEY_DA:
            *valid = _uc_pauth_auth(env, ptr, diversifier, SCTLR_EnDA, &env->keys.apda, true);
            break;
        case UC_ARM64_PAUTH_KEY_DB:
            *valid = _uc_pauth_auth(env, ptr, diversifier, SCTLR_EnDB, &env->keys.apdb, true);
            break;
        case UC_ARM64_PAUTH_KEY_GA:
        default:
            return UC_ERR_ARG;
    }
    return UC_ERR_OK;
}

DEFAULT_VISIBILITY
void uc_init(struct uc_struct *uc)
{
    uc->reg_read = reg_read;
    uc->reg_write = reg_write;
    uc->reg_reset = reg_reset;
    uc->set_pc = arm64_set_pc;
    uc->get_pc = arm64_get_pc;
    uc->release = arm64_release;
    uc->cpus_init = arm64_cpus_init;
    uc->insn_hook_validate = arm64_insn_hook_validate;
    uc->context_size = arm64_context_size;
    uc->context_save = arm64_context_save;
    uc->context_restore = arm64_context_restore;
    uc->pauth_sign = arm64_pauth_sign;
    uc->pauth_strip = arm64_pauth_strip;
    uc->pauth_auth = arm64_pauth_auth;
    uc_common_init(uc);
}
