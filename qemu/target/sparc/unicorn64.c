/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-22: condition codes at engine
 * creation.
 * Modified by NeverD contributors, 2026-12-23: the context size; Y, the
 * floating-point registers, FSR, NPC, PSTATE, FPRS, ASI, GSR and the
 * condition codes; the window registers from the state itself, in a context
 * and after a restore.
 * Modified by NeverD contributors, 2026-12-25: a PC written where the CPU is
 * leaves the branch of its delay slot pending. */

#include "sysemu/cpus.h"
#include "cpu.h"
#include "unicorn_common.h"
#include "uc_priv.h"
#include "unicorn.h"

const int SPARC64_REGS_STORAGE_SIZE = offsetof(CPUSPARCState, irq_manager);

static bool sparc_stop_interrupt(struct uc_struct *uc, int intno)
{
    switch(intno) {
        default:
            return false;
        case TT_ILL_INSN:
            return true;
    }
}

static void sparc_set_pc(struct uc_struct *uc, uint64_t address)
{
    ((CPUSPARCState *)uc->cpu->env_ptr)->pc = address;
    ((CPUSPARCState *)uc->cpu->env_ptr)->npc = address + 4;
}

static uint64_t sparc_get_pc(struct uc_struct *uc)
{
    return ((CPUSPARCState *)uc->cpu->env_ptr)->pc;
}

/* A PC written through the API. NPC, which holds the target of the branch in
 * whose delay slot the CPU is, stays if the PC does not change: a run that
 * ended there, at an access that failed or at its last address, goes on
 * with it. UC is NULL for a context. */
static void write_pc(CPUSPARCState *env, struct uc_struct *uc, target_ulong pc)
{
    const struct uc_outer_code *outer = uc ? uc_outer_insn(uc) : NULL;

    if (env->pc == pc) {
        return;
    }
    env->pc = pc;
    env->npc = pc + 4;
    if (outer && (target_ulong)outer->pc == pc) {
        uc_block_state(env, uc->outer.block_state, true);
    }
}

static void sparc_release(void *ctx)
{
    release_common(ctx);

#if 0
    int i;
    TCGContext *tcg_ctx = (TCGContext *) ctx;
    SPARCCPU *cpu = SPARC_CPU(tcg_ctx->uc->cpu);
    CPUSPARCState *env = &cpu->env;

    g_free(tcg_ctx->cpu_wim);
    g_free(tcg_ctx->cpu_cond);
    g_free(tcg_ctx->cpu_cc_src);
    g_free(tcg_ctx->cpu_cc_src2);
    g_free(tcg_ctx->cpu_cc_dst);
    g_free(tcg_ctx->cpu_fsr);
    g_free(tcg_ctx->sparc_cpu_pc);
    g_free(tcg_ctx->cpu_npc);
    g_free(tcg_ctx->cpu_y);
    g_free(tcg_ctx->cpu_tbr);

    for (i = 0; i < 8; i++) {
      g_free(tcg_ctx->cpu_gregs[i]);
    }
    for (i = 0; i < 32; i++) {
        g_free(tcg_ctx->cpu_gpr[i]);
    }

    g_free(tcg_ctx->cpu_PC);
    g_free(tcg_ctx->btarget);
    g_free(tcg_ctx->bcond);
    g_free(tcg_ctx->cpu_dspctrl);

    g_free(tcg_ctx->tb_ctx.tbs);

    g_free(env->def);
#endif
}

/* The current window, from the state itself: regwptr points into the state
 * of the CPU it was saved from, which a context's copy is not. */
static target_ulong *sparc_window(CPUSPARCState *env)
{
    return env->regbase + env->cwp * 16;
}

/* A restored state takes its window pointer from its own registers. */
static uc_err sparc_context_restore(struct uc_struct *uc, uc_context *context)
{
    CPUSPARCState *env = uc->cpu->env_ptr;

    if (context->arch != uc->arch ||
        context->context_size != uc->cpu_context_size) {
        return UC_ERR_ARG;
    }
    memcpy(env, context->data, context->context_size);
    env->regwptr = sparc_window(env);
    return UC_ERR_OK;
}

static void reg_reset(struct uc_struct *uc)
{
    CPUArchState *env = uc->cpu->env_ptr;

    memset(env->gregs, 0, sizeof(env->gregs));
    memset(env->fpr, 0, sizeof(env->fpr));
    memset(env->regbase, 0, sizeof(env->regbase));

    env->pc = 0;
    env->npc = 4;
    env->regwptr = env->regbase;
    /* The CPU is never reset, which leaves cc_op at CC_OP_DYNAMIC: the
     * first instruction to read the carry would call a missing routine.
     * Start with the condition codes in the PSR, as a reset does. */
    env->cc_op = CC_OP_FLAGS;
}

/* fcc0 is FSR bits 10-11; SPARC V9's fcc1 to fcc3 are bits 32-37. */
static int sparc64_fcc_shift(unsigned int regid)
{
    const int n = regid - UC_SPARC_REG_FCC0;
    return n ? 30 + 2 * n : 10;
}

DEFAULT_VISIBILITY
uc_err reg_read(void *_env, int mode, unsigned int regid, void *value,
                       size_t *size)
{
    CPUSPARCState *env = _env;
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_SPARC_REG_G0 && regid <= UC_SPARC_REG_G7) {
        CHECK_REG_TYPE(uint64_t);
        *(uint64_t *)value = env->gregs[regid - UC_SPARC_REG_G0];
    } else if (regid >= UC_SPARC_REG_O0 && regid <= UC_SPARC_REG_O7) {
        CHECK_REG_TYPE(uint64_t);
        *(uint64_t *)value = sparc_window(env)[regid - UC_SPARC_REG_O0];
    } else if (regid >= UC_SPARC_REG_L0 && regid <= UC_SPARC_REG_L7) {
        CHECK_REG_TYPE(uint64_t);
        *(uint64_t *)value = sparc_window(env)[8 + regid - UC_SPARC_REG_L0];
    } else if (regid >= UC_SPARC_REG_I0 && regid <= UC_SPARC_REG_I7) {
        CHECK_REG_TYPE(uint64_t);
        *(uint64_t *)value = sparc_window(env)[16 + regid - UC_SPARC_REG_I0];
    } else if (regid >= UC_SPARC_REG_F0 && regid <= UC_SPARC_REG_F31) {
        /* A single: the even one is the upper half of a double. */
        const int n = regid - UC_SPARC_REG_F0;
        CHECK_REG_TYPE(uint32_t);
        *(uint32_t *)value =
            (n & 1) ? env->fpr[n / 2].l.lower : env->fpr[n / 2].l.upper;
    } else if (regid >= UC_SPARC_REG_F32 && regid <= UC_SPARC_REG_F62) {
        CHECK_REG_TYPE(uint64_t);
        *(uint64_t *)value = env->fpr[16 + regid - UC_SPARC_REG_F32].ll;
    } else if (regid >= UC_SPARC_REG_FCC0 && regid <= UC_SPARC_REG_FCC3) {
        CHECK_REG_TYPE(uint32_t);
        *(uint32_t *)value = (env->fsr >> sparc64_fcc_shift(regid)) & 3;
    } else {
        switch(regid) {
        default:
            break;
        case UC_SPARC_REG_PC:
            CHECK_REG_TYPE(uint64_t);
            *(uint64_t *)value = env->pc;
            break;
        case UC_SPARC_REG_NPC:
            CHECK_REG_TYPE(uint64_t);
            *(uint64_t *)value = env->npc;
            break;
        case UC_SPARC_REG_Y:
            CHECK_REG_TYPE(uint64_t);
            *(uint64_t *)value = env->y;
            break;
        case UC_SPARC_REG_FSR:
            CHECK_REG_TYPE(uint64_t);
            *(uint64_t *)value = env->fsr;
            break;
        case UC_SPARC_REG_ICC:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = cpu_get_ccr(env) & 0xf;
            break;
        case UC_SPARC_REG_XCC:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = (cpu_get_ccr(env) >> 4) & 0xf;
            break;
        case UC_SPARC_REG_PSTATE:
            CHECK_REG_TYPE(uint64_t);
            *(uint64_t *)value = env->pstate;
            break;
        case UC_SPARC_REG_FPRS:
            CHECK_REG_TYPE(uint64_t);
            *(uint64_t *)value = env->fprs;
            break;
        case UC_SPARC_REG_ASI:
            CHECK_REG_TYPE(uint64_t);
            *(uint64_t *)value = env->asi;
            break;
        case UC_SPARC_REG_GSR:
            CHECK_REG_TYPE(uint64_t);
            *(uint64_t *)value = env->gsr;
            break;
        }
    }

    return ret;
}

DEFAULT_VISIBILITY
uc_err reg_write(void *_env, int mode, unsigned int regid, const void *value,
                        size_t *size, int *setpc)
{
    CPUSPARCState *env = _env;
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_SPARC_REG_G0 && regid <= UC_SPARC_REG_G7) {
        CHECK_REG_TYPE(uint64_t);
        env->gregs[regid - UC_SPARC_REG_G0] = *(uint64_t *)value;
    } else if (regid >= UC_SPARC_REG_O0 && regid <= UC_SPARC_REG_O7) {
        CHECK_REG_TYPE(uint64_t);
        sparc_window(env)[regid - UC_SPARC_REG_O0] = *(uint64_t *)value;
    } else if (regid >= UC_SPARC_REG_L0 && regid <= UC_SPARC_REG_L7) {
        CHECK_REG_TYPE(uint64_t);
        sparc_window(env)[8 + regid - UC_SPARC_REG_L0] = *(uint64_t *)value;
    } else if (regid >= UC_SPARC_REG_I0 && regid <= UC_SPARC_REG_I7) {
        CHECK_REG_TYPE(uint64_t);
        sparc_window(env)[16 + regid - UC_SPARC_REG_I0] = *(uint64_t *)value;
    } else if (regid >= UC_SPARC_REG_F0 && regid <= UC_SPARC_REG_F31) {
        const int n = regid - UC_SPARC_REG_F0;
        CHECK_REG_TYPE(uint32_t);
        if (n & 1) {
            env->fpr[n / 2].l.lower = *(uint32_t *)value;
        } else {
            env->fpr[n / 2].l.upper = *(uint32_t *)value;
        }
    } else if (regid >= UC_SPARC_REG_F32 && regid <= UC_SPARC_REG_F62) {
        CHECK_REG_TYPE(uint64_t);
        env->fpr[16 + regid - UC_SPARC_REG_F32].ll = *(uint64_t *)value;
    } else if (regid >= UC_SPARC_REG_FCC0 && regid <= UC_SPARC_REG_FCC3) {
        const int shift = sparc64_fcc_shift(regid);
        CHECK_REG_TYPE(uint32_t);
        env->fsr = (env->fsr & ~(3ULL << shift)) |
                   ((uint64_t)(*(uint32_t *)value & 3) << shift);
    } else {
        switch(regid) {
        default:
            break;
        case UC_SPARC_REG_PC:
            CHECK_REG_TYPE(uint64_t);
            write_pc(env, mode & UC_MODE_CONTEXT_REGS ? NULL : env->uc,
                     *(uint64_t *)value);
            *setpc = 1;
            break;
        case UC_SPARC_REG_NPC:
            CHECK_REG_TYPE(uint64_t);
            env->npc = *(uint64_t *)value;
            *setpc = 1;
            break;
        case UC_SPARC_REG_Y:
            /* Y is 32 bits wide on SPARC V9, as WRY writes it */
            CHECK_REG_TYPE(uint64_t);
            env->y = (uint32_t)*(uint64_t *)value;
            break;
        case UC_SPARC_REG_FSR:
            CHECK_REG_TYPE(uint64_t);
            cpu_put_fsr(env, *(uint64_t *)value);
            break;
        case UC_SPARC_REG_ICC:
            CHECK_REG_TYPE(uint32_t);
            cpu_put_ccr(env, (cpu_get_ccr(env) & 0xf0) |
                             (*(uint32_t *)value & 0xf));
            break;
        case UC_SPARC_REG_XCC:
            CHECK_REG_TYPE(uint32_t);
            cpu_put_ccr(env, (cpu_get_ccr(env) & 0x0f) |
                             ((*(uint32_t *)value & 0xf) << 4));
            break;
        case UC_SPARC_REG_PSTATE:
            /* As WRPR does: the global register set follows AG, IG, MG */
            CHECK_REG_TYPE(uint64_t);
            cpu_change_pstate(env, *(uint64_t *)value & 0xf3f);
            *setpc = 1;
            break;
        case UC_SPARC_REG_FPRS:
            CHECK_REG_TYPE(uint64_t);
            env->fprs = *(uint64_t *)value & 7;
            *setpc = 1;
            break;
        case UC_SPARC_REG_ASI:
            CHECK_REG_TYPE(uint64_t);
            env->asi = *(uint64_t *)value & 0xff;
            *setpc = 1;
            break;
        case UC_SPARC_REG_GSR:
            CHECK_REG_TYPE(uint64_t);
            env->gsr = *(uint64_t *)value;
            break;
        }
    }

    return ret;
}

static int sparc_cpus_init(struct uc_struct *uc, const char *cpu_model)
{
    SPARCCPU *cpu;

    cpu = cpu_sparc_init(uc);
    if (cpu == NULL) {
        return -1;
    }
    return 0;
}

DEFAULT_VISIBILITY
void uc_init(struct uc_struct *uc)
{
    uc->release = sparc_release;
    uc->reg_read = reg_read;
    uc->reg_write = reg_write;
    uc->reg_reset = reg_reset;
    uc->set_pc = sparc_set_pc;
    uc->get_pc = sparc_get_pc;
    uc->stop_interrupt = sparc_stop_interrupt;
    uc->cpus_init = sparc_cpus_init;
    /* All the architectural state precedes irq_manager, as on SPARC32. */
    uc->cpu_context_size = offsetof(CPUSPARCState, irq_manager);
    uc->context_restore = sparc_context_restore;
    uc_common_init(uc);
}
