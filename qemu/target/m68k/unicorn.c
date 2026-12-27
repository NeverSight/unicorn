/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-23: the FPU registers, FPSR
   with the accrued exceptions, CACR on ColdFire; no SR, CACR or FPCR writes
   to a context. */
/* Modified by NeverD contributors, 2026-12-25: the stack pointer in use under
   its own name. */
/* Modified by NeverD contributors, 2026-12-27: what the TLB has of other
   tables goes when the registers of a translation change. */

#include "sysemu/cpus.h"
#include "cpu.h"
#include "unicorn_common.h"
#include "uc_priv.h"
#include "unicorn.h"

M68kCPU *cpu_m68k_init(struct uc_struct *uc);

static void m68k_set_pc(struct uc_struct *uc, uint64_t address)
{
    ((CPUM68KState *)uc->cpu->env_ptr)->pc = address;
}

static uint64_t m68k_get_pc(struct uc_struct *uc)
{
    return ((CPUM68KState *)uc->cpu->env_ptr)->pc;
}

static void m68k_release(void *ctx)
{
    int i;
    TCGContext *tcg_ctx = (TCGContext *)ctx;
    M68kCPU *cpu = (M68kCPU *)tcg_ctx->uc->cpu;
    CPUTLBDesc *d = cpu->neg.tlb.d;
    CPUTLBDescFast *f = cpu->neg.tlb.f;
    CPUTLBDesc *desc;
    CPUTLBDescFast *fast;

    release_common(ctx);
    for (i = 0; i < NB_MMU_MODES; i++) {
        desc = &(d[i]);
        fast = &(f[i]);
        g_free(desc->iotlb);
        g_free(fast->table);
    }
}

static void reg_reset(struct uc_struct *uc)
{
    CPUArchState *env = uc->cpu->env_ptr;

    memset(env->aregs, 0, sizeof(env->aregs));
    memset(env->dregs, 0, sizeof(env->dregs));

    env->pc = 0;
    cpu_m68k_set_ccr(env, 0);
}

DEFAULT_VISIBILITY
uc_err reg_read(void *_env, int mode, unsigned int regid, void *value,
                size_t *size)
{
    CPUM68KState *env = _env;
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_M68K_REG_A0 && regid <= UC_M68K_REG_A7) {
        CHECK_REG_TYPE(uint32_t);
        *(uint32_t *)value = env->aregs[regid - UC_M68K_REG_A0];
    } else if (regid >= UC_M68K_REG_D0 && regid <= UC_M68K_REG_D7) {
        CHECK_REG_TYPE(uint32_t);
        *(uint32_t *)value = env->dregs[regid - UC_M68K_REG_D0];
    } else if (regid >= UC_M68K_REG_FP0 && regid <= UC_M68K_REG_FP7) {
        /* floatx80: the mantissa, then the sign and exponent */
        CHECK_REG_TYPE(char[10]);
        memcpy(value, &env->fregs[regid - UC_M68K_REG_FP0].l.lower, 8);
        memcpy((char *)value + 8, &env->fregs[regid - UC_M68K_REG_FP0].l.upper,
               2);
    } else {
        switch (regid) {
        default:
            break;
        case UC_M68K_REG_PC:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->pc;
            break;
        case UC_M68K_REG_SR:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = cpu_m68k_get_sr(env);
            break;
        case UC_M68K_REG_CR_SFC:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->sfc;
            break;
        case UC_M68K_REG_CR_DFC:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->dfc;
            break;
        case UC_M68K_REG_CR_CACR:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->cacr;
            break;
        case UC_M68K_REG_CR_TC:
            CHECK_REG_TYPE(uint16_t);
            *(uint16_t *)value = env->mmu.tcr;
            break;
        case UC_M68K_REG_CR_MMUSR:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->mmu.mmusr;
            break;
        case UC_M68K_REG_CR_SRP:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->mmu.srp;
            break;
        case UC_M68K_REG_CR_USP:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = *m68k_stack_pointer(env, M68K_USP);
            break;
        case UC_M68K_REG_CR_MSP:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = *m68k_stack_pointer(env, M68K_SSP);
            break;
        case UC_M68K_REG_CR_ISP:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = *m68k_stack_pointer(env, M68K_ISP);
            break;
        case UC_M68K_REG_CR_URP:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->mmu.urp;
            break;
        case UC_M68K_REG_CR_ITT0:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->mmu.ttr[M68K_ITTR0];
            break;
        case UC_M68K_REG_CR_ITT1:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->mmu.ttr[M68K_ITTR1];
            break;
        case UC_M68K_REG_CR_DTT0:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->mmu.ttr[M68K_DTTR0];
            break;
        case UC_M68K_REG_CR_DTT1:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->mmu.ttr[M68K_DTTR1];
            break;
        case UC_M68K_REG_FPCR:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->fpcr;
            break;
        case UC_M68K_REG_FPSR:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = cpu_m68k_get_fpsr(env);
            break;
        case UC_M68K_REG_FPIAR:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->fpiar;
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
    CPUM68KState *env = _env;
    uc_err ret = UC_ERR_ARG;

    /* A context holds the CPU state alone, without the model's features,
     * which SR, CACR and FPCR writes consult: they are refused there. */
    if ((mode & UC_MODE_CONTEXT_REGS) &&
        (regid == UC_M68K_REG_SR || regid == UC_M68K_REG_CR_CACR ||
         regid == UC_M68K_REG_FPCR)) {
        return UC_ERR_ARG;
    }

    if (regid >= UC_M68K_REG_A0 && regid <= UC_M68K_REG_A7) {
        CHECK_REG_TYPE(uint32_t);
        env->aregs[regid - UC_M68K_REG_A0] = *(uint32_t *)value;
    } else if (regid >= UC_M68K_REG_D0 && regid <= UC_M68K_REG_D7) {
        CHECK_REG_TYPE(uint32_t);
        env->dregs[regid - UC_M68K_REG_D0] = *(uint32_t *)value;
    } else if (regid >= UC_M68K_REG_FP0 && regid <= UC_M68K_REG_FP7) {
        CHECK_REG_TYPE(char[10]);
        memcpy(&env->fregs[regid - UC_M68K_REG_FP0].l.lower, value, 8);
        memcpy(&env->fregs[regid - UC_M68K_REG_FP0].l.upper,
               (const char *)value + 8, 2);
    } else {
        switch (regid) {
        default:
            break;
        case UC_M68K_REG_PC:
            CHECK_REG_TYPE(uint32_t);
            env->pc = *(uint32_t *)value;
            *setpc = 1;
            break;
        case UC_M68K_REG_SR:
            CHECK_REG_TYPE(uint32_t);
            cpu_m68k_set_sr(env, *(uint32_t *)value);
            break;
        case UC_M68K_REG_CR_SFC:
            CHECK_REG_TYPE(uint32_t);
            env->sfc = (*(uint32_t *)value) & 7;
            break;
        case UC_M68K_REG_CR_DFC:
            CHECK_REG_TYPE(uint32_t);
            env->dfc = (*(uint32_t *)value) & 7;
            break;
        case UC_M68K_REG_CR_CACR: {
            CHECK_REG_TYPE(uint32_t);
            uint32_t val = *(uint32_t *)value;
            if (m68k_feature(env, M68K_FEATURE_M68020)) {
                env->cacr = val & 0x0000000f;
            } else if (m68k_feature(env, M68K_FEATURE_M68030)) {
                env->cacr = val & 0x00003f1f;
            } else if (m68k_feature(env, M68K_FEATURE_M68040)) {
                env->cacr = val & 0x80008000;
            } else if (m68k_feature(env, M68K_FEATURE_M68060)) {
                env->cacr = val & 0xf8e0e000;
            } else if (m68k_feature(env, M68K_FEATURE_CF_ISA_A)) {
                /* as MOVEC on ColdFire, where it was ignored */
                env->cacr = val;
            }
            m68k_switch_sp(env);
            break;
        }
        case UC_M68K_REG_CR_TC:
            CHECK_REG_TYPE(uint16_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->mmu.tcr,
                                     *(uint16_t *)value);
            break;
        case UC_M68K_REG_CR_MMUSR:
            CHECK_REG_TYPE(uint32_t);
            env->mmu.mmusr = *(uint32_t *)value;
            break;
        case UC_M68K_REG_CR_SRP:
            CHECK_REG_TYPE(uint32_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->mmu.srp,
                                     *(uint32_t *)value);
            break;
        case UC_M68K_REG_CR_USP:
            CHECK_REG_TYPE(uint32_t);
            *m68k_stack_pointer(env, M68K_USP) = *(uint32_t *)value;
            break;
        case UC_M68K_REG_CR_MSP:
            CHECK_REG_TYPE(uint32_t);
            *m68k_stack_pointer(env, M68K_SSP) = *(uint32_t *)value;
            break;
        case UC_M68K_REG_CR_ISP:
            CHECK_REG_TYPE(uint32_t);
            *m68k_stack_pointer(env, M68K_ISP) = *(uint32_t *)value;
            break;
        case UC_M68K_REG_CR_URP:
            CHECK_REG_TYPE(uint32_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->mmu.urp,
                                     *(uint32_t *)value);
            break;
        case UC_M68K_REG_CR_ITT0:
            CHECK_REG_TYPE(uint32_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->mmu.ttr[M68K_ITTR0],
                                     *(uint32_t *)value);
            break;
        case UC_M68K_REG_CR_ITT1:
            CHECK_REG_TYPE(uint32_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->mmu.ttr[M68K_ITTR1],
                                     *(uint32_t *)value);
            break;
        case UC_M68K_REG_CR_DTT0:
            CHECK_REG_TYPE(uint32_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->mmu.ttr[M68K_DTTR0],
                                     *(uint32_t *)value);
            break;
        case UC_M68K_REG_CR_DTT1:
            CHECK_REG_TYPE(uint32_t);
            UC_WRITE_TRANSLATION_REG(env, mode, env->mmu.ttr[M68K_DTTR1],
                                     *(uint32_t *)value);
            break;
        case UC_M68K_REG_FPCR:
            /* as FMOVE to FPCR: the rounding mode and precision too */
            CHECK_REG_TYPE(uint32_t);
            cpu_m68k_set_fpcr(env, *(uint32_t *)value);
            break;
        case UC_M68K_REG_FPSR:
            /* as FMOVE to FPSR: the accrued exceptions too */
            CHECK_REG_TYPE(uint32_t);
            cpu_m68k_set_fpsr(env, *(uint32_t *)value);
            break;
        case UC_M68K_REG_FPIAR:
            CHECK_REG_TYPE(uint32_t);
            env->fpiar = *(uint32_t *)value;
            break;
        }
    }

    CHECK_RET_DEPRECATE(ret, regid);
    return ret;
}

static int m68k_cpus_init(struct uc_struct *uc, const char *cpu_model)
{
    M68kCPU *cpu;

    cpu = cpu_m68k_init(uc);
    if (cpu == NULL) {
        return -1;
    }
    return 0;
}

static uc_err context_restore(struct uc_struct *uc, uc_context *context)
{
    CPUM68KState *env = uc->cpu->env_ptr;
    const CPUM68KState *saved = (const CPUM68KState *)context->data;
    bool same;

    same = UC_SAME_FIELD(env, saved, mmu.tcr) &&
           UC_SAME_FIELD(env, saved, mmu.urp) &&
           UC_SAME_FIELD(env, saved, mmu.srp) &&
           UC_SAME_FIELD(env, saved, mmu.ttr);
    memcpy(env, saved, context->context_size);
    if (!same) {
        tlb_flush(uc->cpu);
    }
    return UC_ERR_OK;
}

DEFAULT_VISIBILITY
void uc_init(struct uc_struct *uc)
{
    uc->release = m68k_release;
    uc->reg_read = reg_read;
    uc->reg_write = reg_write;
    uc->reg_reset = reg_reset;
    uc->set_pc = m68k_set_pc;
    uc->get_pc = m68k_get_pc;
    uc->cpus_init = m68k_cpus_init;
    uc->cpu_context_size = offsetof(CPUM68KState, end_reset_fields);
    uc->context_restore = context_restore;
    uc_common_init(uc);
}
