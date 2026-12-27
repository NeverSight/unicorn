/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-23: XER through its split
   flags; AltiVec and VSX registers; contexts without the SPR callbacks; no
   FPSCR writes to a context.
   Modified by NeverD contributors, 2026-12-27: a context brings registers
   only; the timers of an engine end with it. */

#include "qemu/osdep.h"
#include "hw/ppc/ppc.h"
#include "sysemu/cpus.h"
#include "cpu.h"
#include "unicorn_common.h"
#include "uc_priv.h"
#include "unicorn.h"
#include "helper_regs.h"
#include "mmu-hash64.h"
#include "exec/helper-proto.h"
#include "cpu.h"

#ifdef TARGET_PPC64
typedef uint64_t ppcreg_t;
#else
typedef uint32_t ppcreg_t;
#endif

// Unicorn version to ensure writing MSR without exception
static inline int uc_ppc_store_msr(CPUPPCState *env, target_ulong value,
                                   int alter_hv)
{
    // int excp;
    // CPUState *cs = env_cpu(env);

    // excp = 0;
    value &= env->msr_mask;

    /* Neither mtmsr nor guest state can alter HV */
    if (!alter_hv || !(env->msr & MSR_HVB)) {
        value &= ~MSR_HVB;
        value |= env->msr & MSR_HVB;
    }
    if (((value >> MSR_IR) & 1) != msr_ir ||
        ((value >> MSR_DR) & 1) != msr_dr) {
        // cpu_interrupt_exittb(cs);
    }
    if ((env->mmu_model & POWERPC_MMU_BOOKE) &&
        ((value >> MSR_GS) & 1) != msr_gs) {
        // cpu_interrupt_exittb(cs);
    }
    if (unlikely((env->flags & POWERPC_FLAG_TGPR) &&
                 ((value ^ env->msr) & (1 << MSR_TGPR)))) {
        /* Swap temporary saved registers with GPRs */
        hreg_swap_gpr_tgpr(env);
    }
    if (unlikely((value >> MSR_EP) & 1) != msr_ep) {
        /* Change the exception prefix on PowerPC 601 */
        env->excp_prefix = ((value >> MSR_EP) & 1) * 0xFFF00000;
    }
    /*
     * If PR=1 then EE, IR and DR must be 1
     *
     * Note: We only enforce this on 64-bit server processors.
     * It appears that:
     * - 32-bit implementations supports PR=1 and EE/DR/IR=0 and MacOS
     *   exploits it.
     * - 64-bit embedded implementations do not need any operation to be
     *   performed when PR is set.
     */
    if (is_book3s_arch2x(env) && ((value >> MSR_PR) & 1)) {
        value |= (1 << MSR_EE) | (1 << MSR_DR) | (1 << MSR_IR);
    }

    env->msr = value;
    hreg_compute_hflags(env);

    // if (unlikely(msr_pow == 1)) {
    //     if (!env->pending_interrupts && (*env->check_pow)(env)) {
    //         cs->halted = 1;
    //         excp = EXCP_HALTED;
    //     }
    // }

    return 0;
}

static void ppc_set_pc(struct uc_struct *uc, uint64_t address)
{
    ((CPUPPCState *)uc->cpu->env_ptr)->nip = address;
}

static uint64_t ppc_get_pc(struct uc_struct *uc)
{
    return ((CPUPPCState *)uc->cpu->env_ptr)->nip;
}

void ppc_cpu_instance_finalize(CPUState *obj);
void ppc_cpu_unrealize(CPUState *dev);
static void ppc_release(void *ctx)
{
    int i;
    TCGContext *tcg_ctx = (TCGContext *)ctx;
    PowerPCCPU *cpu = (PowerPCCPU *)tcg_ctx->uc->cpu;
    CPUPPCState *env = &cpu->env;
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

    for (i = 0; i < 32; i++) {
        g_free(tcg_ctx->cpu_gpr[i]);
    }
    //    g_free(tcg_ctx->cpu_PC);
    g_free(tcg_ctx->btarget);
    g_free(tcg_ctx->bcond);
    g_free(tcg_ctx->cpu_dspctrl);

    //    g_free(tcg_ctx->tb_ctx.tbs);

    if (env->nb_tlb != 0) {
        switch (env->tlb_type) {
        case TLB_6XX:
            g_free(env->tlb.tlb6);
            break;
        case TLB_EMB:
            g_free(env->tlb.tlbe);
            break;
        case TLB_MAS:
            g_free(env->tlb.tlbm);
            break;
        }
    }

    if (env->tb_env) {
        timer_free(env->tb_env->decr_timer);
        timer_free(env->tb_env->hdecr_timer);
        g_free(env->tb_env);
    }

    ppc_cpu_instance_finalize(tcg_ctx->uc->cpu);
    ppc_cpu_unrealize(tcg_ctx->uc->cpu);
}

static void reg_reset(struct uc_struct *uc)
{
    CPUArchState *env;
    env = uc->cpu->env_ptr;
    memset(env->gpr, 0, sizeof(env->gpr));

    env->nip = 0;
}

// http://www.csit-sun.pub.ro/~cpop/Documentatie_SMP/Motorola_PowerPC/PowerPc/GenInfo/pemch2.pdf
DEFAULT_VISIBILITY
uc_err reg_read(void *_env, int mode, unsigned int regid, void *value,
                size_t *size)
{
    CPUPPCState *env = _env;
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_PPC_REG_0 && regid <= UC_PPC_REG_31) {
        CHECK_REG_TYPE(ppcreg_t);
        *(ppcreg_t *)value = env->gpr[regid - UC_PPC_REG_0];
    } else if (regid >= UC_PPC_REG_FPR0 && regid <= UC_PPC_REG_FPR31) {
        CHECK_REG_TYPE(uint64_t);
        *(uint64_t *)value = env->vsr[regid - UC_PPC_REG_FPR0].VsrD(0);
    } else if (regid >= UC_PPC_REG_CR0 && regid <= UC_PPC_REG_CR7) {
        CHECK_REG_TYPE(uint32_t);
        *(uint32_t *)value = env->crf[regid - UC_PPC_REG_CR0];
    } else if (regid >= UC_PPC_REG_V0 && regid <= UC_PPC_REG_V31) {
        /* The least significant doubleword first. */
        ppc_avr_t *v = cpu_avr_ptr(env, regid - UC_PPC_REG_V0);
        CHECK_REG_TYPE(uint64_t[2]);
        ((uint64_t *)value)[0] = v->VsrD(1);
        ((uint64_t *)value)[1] = v->VsrD(0);
    } else if (regid >= UC_PPC_REG_VS0 && regid <= UC_PPC_REG_VS31) {
        ppc_vsr_t *v = &env->vsr[regid - UC_PPC_REG_VS0];
        CHECK_REG_TYPE(uint64_t[2]);
        ((uint64_t *)value)[0] = v->VsrD(1);
        ((uint64_t *)value)[1] = v->VsrD(0);
    } else if (regid == UC_PPC_REG_VSCR) {
        CHECK_REG_TYPE(uint32_t);
        *(uint32_t *)value = helper_mfvscr(env);
    } else if (regid == UC_PPC_REG_VRSAVE) {
        CHECK_REG_TYPE(uint32_t);
        *(uint32_t *)value = (uint32_t)env->spr[SPR_VRSAVE];
    } else {
        switch (regid) {
        default:
            break;
        case UC_PPC_REG_PC:
            CHECK_REG_TYPE(ppcreg_t);
            *(ppcreg_t *)value = env->nip;
            break;
        case UC_PPC_REG_CR: {
            CHECK_REG_TYPE(uint32_t);
            int i;
            uint32_t val = 0;
            for (i = 0; i < 8; i++) {
                val <<= 4;
                val |= env->crf[i];
            }
            *(uint32_t *)value = val;
            break;
        }
        case UC_PPC_REG_LR:
            CHECK_REG_TYPE(ppcreg_t);
            *(ppcreg_t *)value = env->lr;
            break;
        case UC_PPC_REG_CTR:
            CHECK_REG_TYPE(ppcreg_t);
            *(ppcreg_t *)value = env->ctr;
            break;
        case UC_PPC_REG_MSR:
            CHECK_REG_TYPE(ppcreg_t);
            *(ppcreg_t *)value = env->msr;
            break;
        case UC_PPC_REG_XER:
            /* SO, OV and CA (and OV32 and CA32) live apart from env->xer. */
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = cpu_read_xer(env);
            break;
        case UC_PPC_REG_FPSCR:
            CHECK_REG_TYPE(uint32_t);
            *(uint32_t *)value = env->fpscr;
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
    CPUPPCState *env = _env;
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_PPC_REG_0 && regid <= UC_PPC_REG_31) {
        CHECK_REG_TYPE(ppcreg_t);
        env->gpr[regid - UC_PPC_REG_0] = *(ppcreg_t *)value;
    } else if (regid >= UC_PPC_REG_FPR0 && regid <= UC_PPC_REG_FPR31) {
        CHECK_REG_TYPE(uint64_t);
        env->vsr[regid - UC_PPC_REG_FPR0].VsrD(0) = *(uint64_t *)value;
    } else if (regid >= UC_PPC_REG_CR0 && regid <= UC_PPC_REG_CR7) {
        CHECK_REG_TYPE(uint32_t);
        env->crf[regid - UC_PPC_REG_CR0] = (*(uint32_t *)value) & 0b1111;
    } else if (regid >= UC_PPC_REG_V0 && regid <= UC_PPC_REG_V31) {
        ppc_avr_t *v = cpu_avr_ptr(env, regid - UC_PPC_REG_V0);
        CHECK_REG_TYPE(uint64_t[2]);
        v->VsrD(1) = ((const uint64_t *)value)[0];
        v->VsrD(0) = ((const uint64_t *)value)[1];
    } else if (regid >= UC_PPC_REG_VS0 && regid <= UC_PPC_REG_VS31) {
        ppc_vsr_t *v = &env->vsr[regid - UC_PPC_REG_VS0];
        CHECK_REG_TYPE(uint64_t[2]);
        v->VsrD(1) = ((const uint64_t *)value)[0];
        v->VsrD(0) = ((const uint64_t *)value)[1];
    } else if (regid == UC_PPC_REG_VSCR) {
        /* Keeps SAT apart and the NJ bit in the vector float status. */
        CHECK_REG_TYPE(uint32_t);
        helper_mtvscr(env, *(const uint32_t *)value);
    } else if (regid == UC_PPC_REG_VRSAVE) {
        CHECK_REG_TYPE(uint32_t);
        env->spr[SPR_VRSAVE] = *(const uint32_t *)value;
    } else {
        switch (regid) {
        default:
            break;
        case UC_PPC_REG_PC:
            CHECK_REG_TYPE(ppcreg_t);
            env->nip = *(ppcreg_t *)value;
            *setpc = 1;
            break;
        case UC_PPC_REG_CR: {
            CHECK_REG_TYPE(uint32_t);
            int i;
            uint32_t val = *(uint32_t *)value;
            for (i = 7; i >= 0; i--) {
                env->crf[i] = val & 0b1111;
                val >>= 4;
            }
            break;
        }
        case UC_PPC_REG_LR:
            CHECK_REG_TYPE(ppcreg_t);
            env->lr = *(ppcreg_t *)value;
            break;
        case UC_PPC_REG_CTR:
            CHECK_REG_TYPE(ppcreg_t);
            env->ctr = *(ppcreg_t *)value;
            break;
        case UC_PPC_REG_MSR:
            CHECK_REG_TYPE(ppcreg_t);
            uc_ppc_store_msr(env, *(ppcreg_t *)value, 0);
            break;
        case UC_PPC_REG_XER:
            CHECK_REG_TYPE(uint32_t);
            cpu_write_xer(env, *(uint32_t *)value);
            break;
        case UC_PPC_REG_FPSCR:
            CHECK_REG_TYPE(uint32_t);
            /* An enabled exception the store finds marks the CPU, which a
             * context lacks. */
            if (mode & UC_MODE_CONTEXT_REGS) {
                return UC_ERR_ARG;
            }
            do_store_fpscr(env, *(uint32_t *)value, 0xffffffff);
            break;
        }
    }

    CHECK_RET_DEPRECATE(ret, regid);
    return ret;
}

PowerPCCPU *cpu_ppc_init(struct uc_struct *uc);
static int ppc_cpus_init(struct uc_struct *uc, const char *cpu_model)
{
    PowerPCCPU *cpu;

    cpu = cpu_ppc_init(uc);
    if (cpu == NULL) {
        return -1;
    }
    return 0;
}

/*
 * A context leaves out spr_cb, the model's SPR access callbacks, names and
 * reset values: the CPU's creation sets them once, and they are most of the
 * CPU state. The context keeps its layout, so registers read from it as
 * before.
 */
#define PPC_CONTEXT_SKIP offsetof(CPUPPCState, spr_cb)
#define PPC_CONTEXT_RESUME \
    (PPC_CONTEXT_SKIP + sizeof(((CPUPPCState *)0)->spr_cb))

static uc_err ppc_context_save(struct uc_struct *uc, uc_context *context)
{
    const char *env = uc->cpu->env_ptr;

    memcpy(context->data, env, PPC_CONTEXT_SKIP);
    memcpy(context->data + PPC_CONTEXT_RESUME, env + PPC_CONTEXT_RESUME,
           context->context_size - PPC_CONTEXT_RESUME);
    return UC_ERR_OK;
}

/* Whether the entries of the TLB of one state hold for the other. */
static bool same_translation(const CPUPPCState *a, const CPUPPCState *b)
{
    static const uint16_t sprs[] = {
        SPR_SDR1,       SPR_LPCR,       SPR_PTCR,       SPR_LPIDR,
        SPR_BOOKE_PID,  SPR_BOOKE_PID1, SPR_BOOKE_PID2, SPR_BOOKE_EPLC,
        SPR_BOOKE_EPSC, SPR_40x_PID,    SPR_40x_ZPR,    SPR_MMUCSR0,
    };

    for (size_t i = 0; i < ARRAY_SIZE(sprs); i++) {
        if (a->spr[sprs[i]] != b->spr[sprs[i]]) {
            return false;
        }
    }
#if defined(TARGET_PPC64)
    if (!UC_SAME_FIELD(a, b, slb)) {
        return false;
    }
#endif
    return UC_SAME_FIELD(a, b, sr) && UC_SAME_FIELD(a, b, DBAT) &&
           UC_SAME_FIELD(a, b, IBAT) && UC_SAME_FIELD(a, b, pb);
}

/* Another model has other registers behind the numbers of the special ones,
 * and an MMU of another size. */
static bool same_model(const CPUPPCState *a, const CPUPPCState *b)
{
    return a->spr[SPR_PVR] == b->spr[SPR_PVR] && a->mmu_model == b->mmu_model &&
           a->nb_tlb == b->nb_tlb && a->insns_flags == b->insns_flags &&
           a->insns_flags2 == b->insns_flags2;
}

static uc_err ppc_context_restore(struct uc_struct *uc, uc_context *context)
{
    CPUPPCState *env = uc->cpu->env_ptr;
    const CPUPPCState *saved = (const CPUPPCState *)context->data;
    /* What ends with an engine stays with it: the entries that a program has
     * put into the TLB, and the devices. */
    const ppc_tlb_t tlb = env->tlb;
    const int last_way = env->last_way;
    ppc_tb_t *const tb_env = env->tb_env;
    ppc_dcr_t *const dcr_env = env->dcr_env;
    void **const irq_inputs = env->irq_inputs;
    void *const load_info = env->load_info;
    bool flush;

    if (!same_model(env, saved)) {
        return UC_ERR_ARG;
    }
    flush = env->tlb_need_flush || !same_translation(env, saved);
    memcpy(env, context->data, PPC_CONTEXT_SKIP);
    memcpy((char *)env + PPC_CONTEXT_RESUME, context->data + PPC_CONTEXT_RESUME,
           context->context_size - PPC_CONTEXT_RESUME);
    env->tlb = tlb;
    env->last_way = last_way;
    env->tb_env = tb_env;
    env->dcr_env = dcr_env;
    env->irq_inputs = irq_inputs;
    env->load_info = load_info;
    if (!flush) {
        return UC_ERR_OK;
    }
#if defined(TARGET_PPC64)
    /* An entry of the SLB refers to the page sizes of its engine. */
    for (size_t i = 0; i < ARRAY_SIZE(env->slb); i++) {
        if (env->slb[i].sps) {
            ppc_store_slb(env_archcpu(env), i, env->slb[i].esid,
                          env->slb[i].vsid);
        }
    }
#endif
    tlb_flush(uc->cpu);
    return UC_ERR_OK;
}

DEFAULT_VISIBILITY
void uc_init(struct uc_struct *uc)
{
    uc->reg_read = reg_read;
    uc->reg_write = reg_write;
    uc->reg_reset = reg_reset;
    uc->release = ppc_release;
    uc->set_pc = ppc_set_pc;
    uc->get_pc = ppc_get_pc;
    uc->cpus_init = ppc_cpus_init;
    uc->cpu_context_size = offsetof(CPUPPCState, uc);
    uc->context_save = ppc_context_save;
    uc->context_restore = ppc_context_restore;
    uc_common_init(uc);
}
