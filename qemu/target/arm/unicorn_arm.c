/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-22: coprocessor registers the
 * register API cannot access.
 * Modified by NeverD contributors, 2026-12-23: YIELD and WFE do not stop a
 * run; a run's exit keeps the Thumb state; register access in a context keeps
 * to its state. */
/* Modified by NeverD contributors, 2026-12-25: the IT state follows the
 * PC; a run goes on where a hook has dealt with a wrong instruction set.
 * Modified by NeverD contributors, 2026-12-26: the registers of the M profile
 * are accessible in unprivileged thread mode; writes of CONTROL and of the
 * debug registers.
 * Modified by NeverD contributors, 2026-12-27: what the TLB has of other
 * tables or regions goes when a context is restored; system registers are
 * looked up by the CPU; the low bits of the stack pointer of the M profile. */
/* Modified by NeverD contributors, 2026-12-30: packed register buffers and
 * coprocessor input descriptors. */

/* Modified by NeverD contributors, 2026-12-31:
 * avoid rebuilding an empty set of breakpoints on context restore. */
/* Modified by NeverD contributors, 2026-12-31: share ARM register
 * transfers between scalar access and live batches. */
#include "qemu/typedefs.h"
#include "unicorn/unicorn.h"
#include "sysemu/cpus.h"
#include "sysemu/tcg.h"
#include "cpu.h"
#include "internals.h"
#include "uc_priv.h"
#include "unicorn_common.h"
#include "unicorn.h"
#include "unicorn_cp_reg.h"
#include "stdio.h"
#include "inttypes.h"

ARMCPU *cpu_arm_init(struct uc_struct *uc);

static void arm_set_pc(struct uc_struct *uc, uint64_t address)
{
    CPUARMState *env = uc->cpu->env_ptr;

    /* A run's exit at the start of a block sets the PC with the block's
     * address, which has no Thumb bit: the block runs in the current state,
     * which stays. Only a set bit 0 selects Thumb. */
    env->pc = address;
    env->regs[15] = address & ~1;
    if (address & 1) {
        env->thumb = 1;
    }
}

static uint64_t arm_get_pc(struct uc_struct *uc)
{
    return ((CPUARMState *)uc->cpu->env_ptr)->regs[15] |
           ((CPUARMState *)uc->cpu->env_ptr)->thumb;
}

static void arm_release(void *ctx)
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
    CPUArchState *env;
    (void)uc;

    env = uc->cpu->env_ptr;
    memset(env->regs, 0, sizeof(env->regs));

    env->pc = 0;
}

/* these functions are implemented in helper.c. */
#include "exec/helper-head.h"
uint32_t HELPER(v7m_mrs)(CPUARMState *env, uint32_t reg);
void HELPER(v7m_msr)(CPUARMState *env, uint32_t reg, uint32_t val);

static uint32_t v7m_mrs_xpsr(CPUARMState *env, uint32_t reg)
{
    uint32_t mask = 0;

    if (reg & 1) {
        mask |= XPSR_EXCP; /* IPSR (unpriv. reads as zero) */
    }

    if (!(reg & 4)) {
        mask |= XPSR_NZCV | XPSR_Q; /* APSR */
        if (arm_feature(env, ARM_FEATURE_THUMB_DSP)) {
            mask |= XPSR_GE;
        }
    }

    if (reg & 2) {
        mask |= (XPSR_IT_0_1 | XPSR_IT_2_7 | XPSR_T); /* EPSR */
    }

    return xpsr_read(env) & mask;
}

/* The IT state and the instruction set have been written, which a run that a
 * callback starts leaves changed: the callback's own write holds. BEFORE is
 * the IT state that was replaced. One that is written back as the callback
 * has found it is no new one, whatever has been written in between. */
static void note_block_state(CPUARMState *env, uint32_t before)
{
    uc_engine *uc = env->uc;

    if (!uc) {
        /* env is a context */
        return;
    }
    if (uc->it_state_written < 0) {
        uc->it_state_before = uc_outer_insn(uc) && !uc->outer_state_written
                                  ? uc->outer.block_state[2]
                                  : before;
    }
    uc->it_state_written = env->condexec_bits != uc->it_state_before
                               ? env->condexec_bits
                               : -1;
    uc->outer_state_written = true;
}

/* As arm_lduw_code, without a TLB fill, which can call hooks. */
static bool read_thumb_code(CPUARMState *env, uint32_t addr, uint16_t *insn)
{
    uc_engine *uc = env->uc;
    CPUState *cs = env_cpu(env);
    const bool swapped = arm_sctlr_b(env);
    CPUTLBEntry *entry;
    uint8_t code[2];

    if (swapped) {
        addr ^= 2;
    }
    entry = tlb_entry(env, cpu_mmu_index(env, true), addr);
    if (entry->addr_code == (addr & TARGET_PAGE_MASK)) {
        memcpy(code, (void *)((uintptr_t)addr + entry->addend), sizeof(code));
    } else if (cs->cc->tlb_fill != cs->cc->tlb_fill_cpu ||
               cpu_memory_rw_debug(cs, addr, code, sizeof(code), false)) {
        return false;
    }
    *insn = lduw_p(code);
    if (bswap_code(swapped)) {
        *insn = bswap16(*insn);
    }
    return true;
}

/* Whether PC is AT, where the IT state is STATE, or an instruction behind it
 * in the same IT block. If so, the IT state goes on to PC. */
static bool it_state_reaches(CPUARMState *env, uint32_t at, uint32_t state,
                             uint32_t pc)
{
    while (at != pc) {
        uint16_t insn;

        if (!(state & 0xf) || !read_thumb_code(env, at, &insn)) {
            return false;
        }
        at += insn >= 0xe800 ? 4 : 2;
        state = (state & 0xe0) | ((state << 1) & 0x1f);
    }
    env->condexec_bits = state & 0xf ? state : 0;
    return true;
}

/* The PC is written, by the API or because a run begins there. The IT state
 * is that of the instruction the CPU is at, or that the callback was called
 * for. An instruction behind it in the same IT block has the state of its
 * own place there, and any other one is in no IT block, unless the caller
 * has written a state to go with it. */
static void move_it_state(CPUARMState *env, uint32_t pc)
{
    uc_engine *uc = env->uc;
    const uint32_t state = env->condexec_bits;
    const struct uc_outer_code *outer;
    bool written;

    if (!uc) {
        return;
    }
    written = uc->it_state_written == state;
    uc->it_state_written = -1;
    outer = uc_outer_insn(uc);
    if (!state && !outer) {
        /* No IT block is near. */
        return;
    }
    /* What the callback has written goes with its own instruction. */
    if (!(outer && uc->outer_state_written) &&
        it_state_reaches(env, env->regs[15], state, pc)) {
        return;
    }
    if (outer && it_state_reaches(env, outer->pc & ~1,
                                  uc->outer_state_written
                                      ? state
                                      : outer->block_state[0],
                                  pc)) {
        return;
    }
    if (!written) {
        env->condexec_bits = 0;
    }
}

static void v7m_msr_xpsr(CPUARMState *env, bool in_context, uint32_t mask,
                         uint32_t reg, uint32_t val)
{
    const uint32_t it_state = env->condexec_bits;
    uint32_t xpsrmask = 0;

    if (reg & 1) {
        xpsrmask |= XPSR_EXCP;
    }

    if (!(reg & 4)) {
        if (mask & 8) {
            xpsrmask |= XPSR_NZCV | XPSR_Q;
        }
        if ((mask & 4) && arm_feature(env, ARM_FEATURE_THUMB_DSP)) {
            xpsrmask |= XPSR_GE;
        }
    }

    if (reg & 2) {
        xpsrmask |= (XPSR_IT_0_1 | XPSR_IT_2_7 | XPSR_T);
    }

    xpsr_write(env, val, xpsrmask);
    if (reg & 2) {
        note_block_state(env, it_state);
    }
    if (!in_context) {
        arm_rebuild_hflags(env);
    }
}

/* MRS and MSR, but whatever the code that runs may access: unprivileged code
 * reads most of these registers as zero, and its writes are ignored. */
static uint32_t v7m_read(CPUARMState *env, uint32_t reg)
{
    uint32_t *control = &env->v7m.control[env->v7m.secure];
    const uint32_t unprivileged = *control & R_V7M_CONTROL_NPRIV_MASK;
    uint32_t value;

    *control &= ~R_V7M_CONTROL_NPRIV_MASK;
    value = helper_v7m_mrs(env, reg);
    *control |= unprivileged;
    return value;
}

static void v7m_write(CPUARMState *env, bool in_context, uint32_t reg,
                      uint32_t value)
{
    uint32_t *control = &env->v7m.control[env->v7m.secure];
    const uint32_t unprivileged = *control & R_V7M_CONTROL_NPRIV_MASK;

    *control &= ~R_V7M_CONTROL_NPRIV_MASK;
    helper_v7m_msr(env, reg, value);
    if (reg != 20) {
        *control |= unprivileged;
    } else if (!in_context) {
        /* Whether the code is privileged is cached. */
        arm_rebuild_hflags(env);
    }
}

static const ARMCPRegInfo *lookup_cp_reg(CPUARMState *env,
                                         const uc_arm_cp_reg *cp)
{
    ARMCPU *cpu;
    int ns = cp->sec ? 0 : 1;

    // A context has no cp_regs to look the register up in.
    if (!env->uc) {
        return NULL;
    }

    cpu = ARM_CPU(env->uc->cpu);
    return get_arm_cp_reginfo(cpu, ENCODE_CP_REG(cp->cp, cp->is64, ns, cp->crn,
                                                 cp->crm, cp->opc1, cp->opc2));
}

/* A descriptor may start at any byte. A read updates only val, leaving
 * the selector fields and any padding before val alone. */
static QEMU_NOINLINE uc_err read_cp_reg(CPUARMState *env, void *value)
{
    uc_arm_cp_reg cp;
    const ARMCPRegInfo *ri;
    uint64_t raw;

    memcpy(&cp, value, offsetof(uc_arm_cp_reg, val));
    ri = lookup_cp_reg(env, &cp);
    if (!ri || !uc_arm_cp_reg_readable(ri)) {
        return UC_ERR_ARG;
    }

    raw = read_raw_cp_reg(env, ri);
    stq_he_p((uint8_t *)value + offsetof(uc_arm_cp_reg, val),
             cp.is64 ? raw : (uint32_t)raw);
    return UC_ERR_OK;
}

static QEMU_NOINLINE uc_err write_cp_reg(CPUARMState *env, const void *value)
{
    uc_arm_cp_reg cp;
    const ARMCPRegInfo *ri;
    uint64_t mask;

    memcpy(&cp, value, sizeof(cp));
    ri = lookup_cp_reg(env, &cp);
    if (!ri) {
        return UC_ERR_ARG;
    }

    /* Truncate the local copy only, even if this write is refused. */
    mask = cp.is64 ? UINT64_MAX : UINT32_MAX;
    cp.val &= mask;
    if (ri->type & ARM_CP_CONST) {
        return cp.val == (ri->resetvalue & mask) ? UC_ERR_OK : UC_ERR_ARG;
    }
    if (!uc_arm_cp_reg_writable(ri)) {
        return UC_ERR_ARG;
    }

    uc_arm_cp_reg_write(env, ri, cp.val);
    return UC_ERR_OK;
}

/* A context holds the CPU state alone, without the CPU's ID registers and
 * coprocessor table. In it, the writes whose helpers read them are refused:
 * FPSCR, the M-profile special registers MSR writes, and the coprocessor
 * registers, which reads look up too. The hflags the other writes change
 * are rebuilt when the context is restored. */
static bool arm_context_refuses(unsigned int regid, bool write)
{
    switch (regid) {
    case UC_ARM_REG_CP_REG:
        return true;
    case UC_ARM_REG_FPSCR:
    case UC_ARM_REG_MSP:
    case UC_ARM_REG_PSP:
    case UC_ARM_REG_CONTROL:
    case UC_ARM_REG_PRIMASK:
    case UC_ARM_REG_BASEPRI:
    case UC_ARM_REG_BASEPRI_MAX:
    case UC_ARM_REG_FAULTMASK:
        return write;
    default:
        return false;
    }
}

/* Keep the system register switches out of the per-register batch loops. */
static uc_err arm_read_system(CPUARMState *env, unsigned int regid,
                              void *value, size_t *size)
{
    uc_err ret = UC_ERR_ARG;

    switch (regid) {
    case UC_ARM_REG_APSR_NZCV:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, cpsr_read(env) & CPSR_NZCV);
        break;
    case UC_ARM_REG_CPSR:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, cpsr_read(env));
        break;
    case UC_ARM_REG_SPSR:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, env->spsr);
        break;
    case UC_ARM_REG_C1_C0_2:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, env->cp15.cpacr_el1);
        break;
    case UC_ARM_REG_C13_C0_3:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, env->cp15.tpidrro_el[0]);
        break;
    case UC_ARM_REG_FPEXC:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, env->vfp.xregs[ARM_VFP_FPEXC]);
        break;
    case UC_ARM_REG_FPSCR:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, vfp_get_fpscr(env));
        break;
    case UC_ARM_REG_FPSID:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, env->vfp.xregs[ARM_VFP_FPSID]);
        break;
    case UC_ARM_REG_IPSR:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, v7m_mrs_xpsr(env, 5));
        break;
    case UC_ARM_REG_MSP:
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, v7m_read(env, 8));
        break;
    case UC_ARM_REG_PSP:
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, v7m_read(env, 9));
        break;
    case UC_ARM_REG_IAPSR:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, v7m_mrs_xpsr(env, 1));
        break;
    case UC_ARM_REG_EAPSR:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, v7m_mrs_xpsr(env, 2));
        break;
    case UC_ARM_REG_XPSR:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, v7m_mrs_xpsr(env, 3));
        break;
    case UC_ARM_REG_EPSR:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, v7m_mrs_xpsr(env, 6));
        break;
    case UC_ARM_REG_IEPSR:
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, v7m_mrs_xpsr(env, 7));
        break;
    case UC_ARM_REG_PRIMASK:
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, v7m_read(env, 16));
        break;
    case UC_ARM_REG_BASEPRI:
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, v7m_read(env, 17));
        break;
    case UC_ARM_REG_BASEPRI_MAX:
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, v7m_read(env, 18));
        break;
    case UC_ARM_REG_FAULTMASK:
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, v7m_read(env, 19));
        break;
    case UC_ARM_REG_CONTROL:
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, helper_v7m_mrs(env, 20));
        break;
    case UC_ARM_REG_CP_REG:
        CHECK_REG_TYPE(uc_arm_cp_reg);
        ret = read_cp_reg(env, value);
        break;
    case UC_ARM_REG_ESR:
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, env->exception.syndrome);
        break;
    }

    CHECK_RET_DEPRECATE(ret, regid);
    return ret;
}

static inline QEMU_ALWAYS_INLINE uc_err
arm_read_value(CPUARMState *env, unsigned int regid, void *value, size_t *size)
{
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_ARM_REG_R0 && regid <= UC_ARM_REG_R12) {
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, env->regs[regid - UC_ARM_REG_R0]);
    } else if (regid == UC_ARM_REG_PC) {
        CHECK_REG_TYPE(int32_t);
        stl_he_p(value, env->regs[15]);
    } else if (regid >= UC_ARM_REG_Q0 && regid <= UC_ARM_REG_Q15) {
        CHECK_REG_TYPE(uint64_t[2]);
        uint32_t reg_index = regid - UC_ARM_REG_Q0;
        stq_he_p(value, env->vfp.zregs[reg_index].d[0]);
        stq_he_p((uint8_t *)value + sizeof(uint64_t),
                 env->vfp.zregs[reg_index].d[1]);
    } else if (regid >= UC_ARM_REG_D0 && regid <= UC_ARM_REG_D31) {
        CHECK_REG_TYPE(uint64_t);
        uint32_t reg_index = regid - UC_ARM_REG_D0;
        stq_he_p(value, env->vfp.zregs[reg_index / 2].d[reg_index & 1]);
    } else if (regid >= UC_ARM_REG_S0 && regid <= UC_ARM_REG_S31) {
        CHECK_REG_TYPE(uint32_t);
        uint32_t reg_index = regid - UC_ARM_REG_S0;
        uint64_t reg_value = env->vfp.zregs[reg_index / 4].d[reg_index % 4 / 2];

        stl_he_p(value, reg_value >> (32 * (reg_index & 1)));
    } else {
        switch (regid) {
        case UC_ARM_REG_APSR:
            CHECK_REG_TYPE(int32_t);
            if (arm_feature(env, ARM_FEATURE_M)) {
                stl_he_p(value, v7m_mrs_xpsr(env, 0));
            } else {
                stl_he_p(value, cpsr_read(env) &
                                (CPSR_NZCV | CPSR_Q | CPSR_GE));
            }
            break;
        case UC_ARM_REG_SP:
            CHECK_REG_TYPE(int32_t);
            stl_he_p(value, env->regs[13]);
            break;
        case UC_ARM_REG_LR:
            CHECK_REG_TYPE(int32_t);
            stl_he_p(value, env->regs[14]);
            break;
        default:
            return arm_read_system(env, regid, value, size);
        }
    }
    return ret;
}

DEFAULT_VISIBILITY
uc_err reg_read(void *_env, int mode, unsigned int regid, void *value,
                size_t *size)
{
    CPUARMState *env = _env;

    if ((mode & UC_MODE_CONTEXT_REGS) && arm_context_refuses(regid, false)) {
        return UC_ERR_ARG;
    }

    return arm_read_value(env, regid, value, size);
}

/* Only live engines use these loops. Context batches still check each
 * register in reg_read and reg_write. Read each ID after the preceding
 * transfer because an output can alias a later ID. */
uc_err arm_read_batch(struct uc_struct *uc, const int *regs,
                      void *const *vals, int count)
{
    CPUARMState *env = uc->cpu->env_ptr;

    for (int i = 0; i < count; ++i) {
        size_t size = SIZE_MAX;
        uc_err err = arm_read_value(env, regs[i], vals[i], &size);
        if (err) {
            return err;
        }
    }
    return UC_ERR_OK;
}

uc_err arm_read_batch2(struct uc_struct *uc, const int *regs,
                       void *const *vals, size_t *sizes, int count)
{
    CPUARMState *env = uc->cpu->env_ptr;

    for (int i = 0; i < count; ++i) {
        uc_err err = arm_read_value(env, regs[i], vals[i], sizes + i);
        if (err) {
            return err;
        }
    }
    return UC_ERR_OK;
}

/* ldl_he_p returns int. A word written to wider storage must not
 * sign-extend into the adjacent lane or the high half of a register. */
static inline uint32_t arm_reg_word(const void *value)
{
    return (uint32_t)ldl_he_p(value);
}

static uc_err arm_write_system(CPUARMState *env, bool in_context,
                               unsigned int regid, const void *value,
                               size_t *size)
{
    uc_err ret = UC_ERR_ARG;

    switch (regid) {
    case UC_ARM_REG_APSR_NZCV:
        CHECK_REG_TYPE(uint32_t);
        cpsr_write(env, arm_reg_word(value), CPSR_NZCV,
                   CPSRWriteByUnicorn);
        if (!in_context) {
            arm_rebuild_hflags(env);
        }
        break;
    case UC_ARM_REG_CPSR: {
        const uint32_t it_state = env->condexec_bits;
        CHECK_REG_TYPE(uint32_t);
        cpsr_write(env, arm_reg_word(value), ~0, CPSRWriteByUnicorn);
        note_block_state(env, it_state);
        if (!in_context) {
            arm_rebuild_hflags(env);
        }
        break;
    }
    case UC_ARM_REG_SPSR:
        CHECK_REG_TYPE(uint32_t);
        env->spsr = arm_reg_word(value);
        break;
    case UC_ARM_REG_C1_C0_2:
        CHECK_REG_TYPE(int32_t);
        env->cp15.cpacr_el1 = arm_reg_word(value);
        break;
    case UC_ARM_REG_C13_C0_3:
        CHECK_REG_TYPE(int32_t);
        env->cp15.tpidrro_el[0] = arm_reg_word(value);
        break;
    case UC_ARM_REG_FPEXC:
        CHECK_REG_TYPE(int32_t);
        env->vfp.xregs[ARM_VFP_FPEXC] = arm_reg_word(value);
        break;
    case UC_ARM_REG_FPSCR:
        CHECK_REG_TYPE(int32_t);
        vfp_set_fpscr(env, arm_reg_word(value));
        break;
    case UC_ARM_REG_FPSID:
        CHECK_REG_TYPE(int32_t);
        env->vfp.xregs[ARM_VFP_FPSID] = arm_reg_word(value);
        break;
    case UC_ARM_REG_IPSR:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1000, 5, arm_reg_word(value));
        break;
    case UC_ARM_REG_MSP:
        CHECK_REG_TYPE(uint32_t);
        v7m_write(env, in_context, 8, arm_reg_word(value));
        break;
    case UC_ARM_REG_PSP:
        CHECK_REG_TYPE(uint32_t);
        v7m_write(env, in_context, 9, arm_reg_word(value));
        break;
    case UC_ARM_REG_CONTROL:
        CHECK_REG_TYPE(uint32_t);
        v7m_write(env, in_context, 20, arm_reg_word(value));
        break;
    case UC_ARM_REG_EPSR:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1000, 6, arm_reg_word(value));
        break;
    case UC_ARM_REG_IEPSR:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1000, 7, arm_reg_word(value));
        break;
    case UC_ARM_REG_PRIMASK:
        CHECK_REG_TYPE(uint32_t);
        v7m_write(env, in_context, 16, arm_reg_word(value));
        break;
    case UC_ARM_REG_BASEPRI:
        CHECK_REG_TYPE(uint32_t);
        v7m_write(env, in_context, 17, arm_reg_word(value));
        break;
    case UC_ARM_REG_BASEPRI_MAX:
        CHECK_REG_TYPE(uint32_t);
        v7m_write(env, in_context, 18, arm_reg_word(value));
        break;
    case UC_ARM_REG_FAULTMASK:
        CHECK_REG_TYPE(uint32_t);
        v7m_write(env, in_context, 19, arm_reg_word(value));
        break;
    case UC_ARM_REG_APSR_NZCVQ:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1000, 0, arm_reg_word(value));
        break;
    case UC_ARM_REG_APSR_G:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b0100, 0, arm_reg_word(value));
        break;
    case UC_ARM_REG_APSR_NZCVQG:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1100, 0, arm_reg_word(value));
        break;
    case UC_ARM_REG_IAPSR:
    case UC_ARM_REG_IAPSR_NZCVQ:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1000, 1, arm_reg_word(value));
        break;
    case UC_ARM_REG_IAPSR_G:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b0100, 1, arm_reg_word(value));
        break;
    case UC_ARM_REG_IAPSR_NZCVQG:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1100, 1, arm_reg_word(value));
        break;
    case UC_ARM_REG_EAPSR:
    case UC_ARM_REG_EAPSR_NZCVQ:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1000, 2, arm_reg_word(value));
        break;
    case UC_ARM_REG_EAPSR_G:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b0100, 2, arm_reg_word(value));
        break;
    case UC_ARM_REG_EAPSR_NZCVQG:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1100, 2, arm_reg_word(value));
        break;
    case UC_ARM_REG_XPSR:
    case UC_ARM_REG_XPSR_NZCVQ:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1000, 3, arm_reg_word(value));
        break;
    case UC_ARM_REG_XPSR_G:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b0100, 3, arm_reg_word(value));
        break;
    case UC_ARM_REG_XPSR_NZCVQG:
        CHECK_REG_TYPE(uint32_t);
        v7m_msr_xpsr(env, in_context, 0b1100, 3, arm_reg_word(value));
        break;
    case UC_ARM_REG_CP_REG:
        CHECK_REG_TYPE(uc_arm_cp_reg);
        ret = write_cp_reg(env, value);
        if (ret == UC_ERR_OK) {
            arm_rebuild_hflags_arm(env);
        }
        break;
    case UC_ARM_REG_ESR:
        CHECK_REG_TYPE(uint32_t);
        env->exception.syndrome = arm_reg_word(value);
        break;
    }

    CHECK_RET_DEPRECATE(ret, regid);
    return ret;
}

static inline QEMU_ALWAYS_INLINE uc_err
arm_write_value(CPUARMState *env, bool in_context, unsigned int regid,
                const void *value, size_t *size, int *setpc)
{
    uc_err ret = UC_ERR_ARG;

    if (regid >= UC_ARM_REG_R0 && regid <= UC_ARM_REG_R12) {
        CHECK_REG_TYPE(uint32_t);
        env->regs[regid - UC_ARM_REG_R0] = arm_reg_word(value);
    } else if (regid == UC_ARM_REG_PC) {
        uint32_t pc;

        CHECK_REG_TYPE(uint32_t);
        pc = arm_reg_word(value);
        move_it_state(env, pc & ~1u);
        env->pc = pc & ~1u;
        env->thumb = pc & 1;
        if (env->uc) {
            env->uc->thumb = env->thumb;
        }
        env->regs[15] = pc & ~1u;
        *setpc = 1;
    } else if (regid >= UC_ARM_REG_Q0 && regid <= UC_ARM_REG_Q15) {
        CHECK_REG_TYPE(uint64_t[2]);
        uint32_t reg_index = regid - UC_ARM_REG_Q0;
        env->vfp.zregs[reg_index].d[0] = ldq_he_p(value);
        env->vfp.zregs[reg_index].d[1] =
            ldq_he_p((const uint8_t *)value + sizeof(uint64_t));
    } else if (regid >= UC_ARM_REG_D0 && regid <= UC_ARM_REG_D31) {
        CHECK_REG_TYPE(uint64_t);
        uint32_t reg_index = regid - UC_ARM_REG_D0;
        env->vfp.zregs[reg_index / 2].d[reg_index & 1] = ldq_he_p(value);
    } else if (regid >= UC_ARM_REG_S0 && regid <= UC_ARM_REG_S31) {
        CHECK_REG_TYPE(uint32_t);
        uint32_t reg_index = regid - UC_ARM_REG_S0;
        uint64_t *p_reg_value =
            &env->vfp.zregs[reg_index / 4].d[reg_index % 4 / 2];
        uint64_t in_value = arm_reg_word(value);
        if (reg_index % 2 == 0) {
            in_value |= *p_reg_value & 0xffffffff00000000ul;
        } else {
            in_value = (in_value << 32) | (*p_reg_value & 0xfffffffful);
        }

        *p_reg_value = in_value;
    } else {
        switch (regid) {
        case UC_ARM_REG_APSR:
            CHECK_REG_TYPE(uint32_t);
            if (!arm_feature(env, ARM_FEATURE_M)) {
                cpsr_write(env, arm_reg_word(value),
                           (CPSR_NZCV | CPSR_Q | CPSR_GE), CPSRWriteByUnicorn);
                if (!in_context) {
                    arm_rebuild_hflags(env);
                }
            } else {
                // Same with UC_ARM_REG_APSR_NZCVQ
                v7m_msr_xpsr(env, in_context, 0b1000, 0, arm_reg_word(value));
            }
            break;
        case UC_ARM_REG_SP:
            CHECK_REG_TYPE(uint32_t);
            env->regs[13] = arm_reg_word(value);
            if (arm_feature(env, ARM_FEATURE_M)) {
                env->regs[13] &= ~3; /* These bits are always zero. */
            }
            break;
        case UC_ARM_REG_LR:
            CHECK_REG_TYPE(uint32_t);
            env->regs[14] = arm_reg_word(value);
            break;
        default:
            return arm_write_system(env, in_context, regid, value, size);
        }
    }
    return ret;
}

DEFAULT_VISIBILITY
uc_err reg_write(void *_env, int mode, unsigned int regid, const void *value,
                 size_t *size, int *setpc)
{
    CPUARMState *env = _env;
    bool in_context = mode & UC_MODE_CONTEXT_REGS;

    if (in_context && arm_context_refuses(regid, true)) {
        return UC_ERR_ARG;
    }

    return arm_write_value(env, in_context, regid, value, size, setpc);
}

/* Keep setpc for the whole batch, even when a later write fails. */
uc_err arm_write_batch(struct uc_struct *uc, const int *regs,
                       void *const *vals, int count, int *setpc)
{
    CPUARMState *env = uc->cpu->env_ptr;

    for (int i = 0; i < count; ++i) {
        size_t size = SIZE_MAX;
        uc_err err = arm_write_value(env, false, regs[i], vals[i],
                                     &size, setpc);
        if (err) {
            return err;
        }
    }
    return UC_ERR_OK;
}

uc_err arm_write_batch2(struct uc_struct *uc, const int *regs,
                        const void *const *vals, size_t *sizes, int count,
                        int *setpc)
{
    CPUARMState *env = uc->cpu->env_ptr;

    for (int i = 0; i < count; ++i) {
        uc_err err = arm_write_value(env, false, regs[i], vals[i],
                                     sizes + i, setpc);
        if (err) {
            return err;
        }
    }
    return UC_ERR_OK;
}

static bool arm_stop_interrupt(struct uc_struct *uc, int intno)
{
    switch (intno) {
    default:
        /* EXCP_YIELD among them: YIELD leaves the CPU loop, which resumes
           after it, as on AArch64 */
        return false;
    case EXCP_UDEF:
    case EXCP_INVSTATE:
        return true;
    }
}

static uc_err arm_query(struct uc_struct *uc, uc_query_type type,
                        size_t *result)
{
    CPUState *mycpu = uc->cpu;
    uint32_t mode;

    switch (type) {
    case UC_QUERY_MODE:
        // zero out ARM/THUMB mode
        mode = uc->mode & ~(UC_MODE_ARM | UC_MODE_THUMB);
        // THUMB mode or ARM MOde
        mode |=
            ((ARM_CPU(mycpu)->env.thumb != 0) ? UC_MODE_THUMB : UC_MODE_ARM);
        *result = mode;
        return UC_ERR_OK;
    default:
        return UC_ERR_ARG;
    }
}

static bool arm_opcode_hook_invalidate(uint32_t op, uint32_t flags)
{
    if (op != UC_TCG_OP_SUB) {
        return false;
    }

    if (flags == UC_TCG_OP_FLAG_CMP && op != UC_TCG_OP_SUB) {
        return false;
    }

    return true;
}

static int arm_cpus_init(struct uc_struct *uc, const char *cpu_model)
{
    ARMCPU *cpu;

    cpu = cpu_arm_init(uc);
    if (cpu == NULL) {
        return -1;
    }

    return 0;
}

// The strategy is to copy the top part of CPUARMState that does not contain
// any pointers into the context buffer, and zero-fill the remainder.  For all
// fields in the pointer range, data that needs to be saved to the context must
// be manually appended to the end of the buffer.  We need to zero the pointer
// portion in the context buffer, because reg_read/reg_write are accessing some
// of these fields when accessing registers in a context.
#define CONTEXT_COPYSIZE offsetof(CPUARMState, pmsav7)
#define CONTEXT_ZEROSIZE (sizeof(CPUARMState) - CONTEXT_COPYSIZE)

static size_t uc_arm_context_size(struct uc_struct *uc)
{
    size_t ret = CONTEXT_COPYSIZE + CONTEXT_ZEROSIZE;
    ARMCPU *cpu = (ARMCPU *)uc->cpu;
    CPUARMState *env = (CPUARMState *)&cpu->env;
    uint32_t nr;

#define ARM_ENV_CHECK(field)                                                   \
    if (field) {                                                               \
        ret += sizeof(uint32_t) * (nr + 1);                                    \
    } else {                                                                   \
        ret += sizeof(uint32_t);                                               \
    }

    // /* PMSAv7 MPU */
    // struct {
    //     uint32_t *drbar;
    //     uint32_t *drsr;
    //     uint32_t *dracr;
    //     uint32_t rnr[M_REG_NUM_BANKS];
    // } pmsav7;
    // /* PMSAv8 MPU */
    // struct {
    //     /* The PMSAv8 implementation also shares some PMSAv7 config
    //      * and state:
    //      *  pmsav7.rnr (region number register)
    //      *  pmsav7_dregion (number of configured regions)
    //      */
    //     uint32_t *rbar[M_REG_NUM_BANKS];
    //     uint32_t *rlar[M_REG_NUM_BANKS];
    //     uint32_t mair0[M_REG_NUM_BANKS];
    //     uint32_t mair1[M_REG_NUM_BANKS];
    // } pmsav8;
    nr = cpu->pmsav7_dregion;
    ARM_ENV_CHECK(env->pmsav7.drbar)
    ARM_ENV_CHECK(env->pmsav7.drsr)
    ARM_ENV_CHECK(env->pmsav7.dracr)
    ret += sizeof(env->pmsav7.rnr);
    ARM_ENV_CHECK(env->pmsav8.rbar[M_REG_NS])
    ARM_ENV_CHECK(env->pmsav8.rbar[M_REG_S])
    ARM_ENV_CHECK(env->pmsav8.rlar[M_REG_NS])
    ARM_ENV_CHECK(env->pmsav8.rlar[M_REG_S])
    ret += sizeof(env->pmsav8.mair0);
    ret += sizeof(env->pmsav8.mair1);

    // /* v8M SAU */
    // struct {
    //     uint32_t *rbar;
    //     uint32_t *rlar;
    //     uint32_t rnr;
    //     uint32_t ctrl;
    // } sau;
    nr = cpu->sau_sregion;
    ARM_ENV_CHECK(env->sau.rbar)
    ARM_ENV_CHECK(env->sau.rlar)
    ret += sizeof(env->sau.rnr);
    ret += sizeof(env->sau.ctrl);
#undef ARM_ENV_CHECK
    // These fields are never used:
    // void *nvic;
    // const struct arm_boot_info *boot_info;
    // void *gicv3state;
    return ret;
}

static uc_err uc_arm_context_save(struct uc_struct *uc, uc_context *context)
{
    char *p = NULL;
    ARMCPU *cpu = (ARMCPU *)uc->cpu;
    CPUARMState *env = (CPUARMState *)&cpu->env;
    uint32_t nr = 0;

#define ARM_ENV_SAVE(field)                                                    \
    if (!field) {                                                              \
        *(uint32_t *)p = 0;                                                    \
        p += sizeof(uint32_t);                                                 \
    } else {                                                                   \
        *(uint32_t *)p = nr;                                                   \
        p += sizeof(uint32_t);                                                 \
        memcpy(p, (void *)field, sizeof(uint32_t) * nr);                       \
        p += sizeof(uint32_t) * nr;                                            \
    }
    p = context->data;
    memcpy(p, uc->cpu->env_ptr, CONTEXT_COPYSIZE);
    p += CONTEXT_COPYSIZE;
    memset(p, 0, CONTEXT_ZEROSIZE);
    p += CONTEXT_ZEROSIZE;

    nr = cpu->pmsav7_dregion;
    ARM_ENV_SAVE(env->pmsav7.drbar)
    ARM_ENV_SAVE(env->pmsav7.drsr)
    ARM_ENV_SAVE(env->pmsav7.dracr)
    memcpy(p, &env->pmsav7.rnr, sizeof(env->pmsav7.rnr));
    p += sizeof(env->pmsav7.rnr);
    ARM_ENV_SAVE(env->pmsav8.rbar[M_REG_NS])
    ARM_ENV_SAVE(env->pmsav8.rbar[M_REG_S])
    ARM_ENV_SAVE(env->pmsav8.rlar[M_REG_NS])
    ARM_ENV_SAVE(env->pmsav8.rlar[M_REG_S])
    memcpy(p, &env->pmsav8.mair0, sizeof(env->pmsav8.mair0));
    p += sizeof(env->pmsav8.mair0);
    memcpy(p, &env->pmsav8.mair1, sizeof(env->pmsav8.mair1));
    p += sizeof(env->pmsav8.mair1);

    nr = cpu->sau_sregion;
    ARM_ENV_SAVE(env->sau.rbar)
    ARM_ENV_SAVE(env->sau.rlar)
    memcpy(p, &env->sau.rnr, sizeof(env->sau.rnr));
    p += sizeof(env->sau.rnr);
    memcpy(p, &env->sau.ctrl, sizeof(env->sau.ctrl));
    p += sizeof(env->sau.ctrl);

#undef ARM_ENV_SAVE
    return UC_ERR_OK;
}

static uc_err uc_arm_context_restore(struct uc_struct *uc, uc_context *context)
{
    char *p = NULL;
    ARMCPU *cpu = (ARMCPU *)uc->cpu;
    CPUARMState *env = (CPUARMState *)&cpu->env;
    uint32_t nr, ctx_nr;
    /* whether the entries of the TLB hold for what goes in */
    bool same =
        uc_arm_same_translation(env, (const CPUARMState *)context->data);

#define ARM_ENV_RESTORE(field)                                                 \
    ctx_nr = *(uint32_t *)p;                                                   \
    if (ctx_nr != 0) {                                                         \
        p += sizeof(uint32_t);                                                 \
        if (field && nr != 0) {                                                \
            const size_t size = sizeof(uint32_t) * MIN(ctx_nr, nr);            \
            same &= !memcmp(field, p, size);                                   \
            memcpy(field, p, size);                                            \
        }                                                                      \
        p += sizeof(uint32_t) * ctx_nr;                                        \
    } else {                                                                   \
        p += sizeof(uint32_t);                                                 \
    }

    p = context->data;
    same &= UC_SAME_FIELD(env, (const CPUARMState *)p, v7m.mpu_ctrl);
    memcpy(uc->cpu->env_ptr, p, CONTEXT_COPYSIZE);
    p += CONTEXT_COPYSIZE + CONTEXT_ZEROSIZE;

    nr = cpu->pmsav7_dregion;
    ARM_ENV_RESTORE(env->pmsav7.drbar)
    ARM_ENV_RESTORE(env->pmsav7.drsr)
    ARM_ENV_RESTORE(env->pmsav7.dracr)
    memcpy(&env->pmsav7.rnr, p, sizeof(env->pmsav7.rnr));
    p += sizeof(env->pmsav7.rnr);
    ARM_ENV_RESTORE(env->pmsav8.rbar[M_REG_NS])
    ARM_ENV_RESTORE(env->pmsav8.rbar[M_REG_S])
    ARM_ENV_RESTORE(env->pmsav8.rlar[M_REG_NS])
    ARM_ENV_RESTORE(env->pmsav8.rlar[M_REG_S])
    memcpy(&env->pmsav8.mair0, p, sizeof(env->pmsav8.mair0));
    p += sizeof(env->pmsav8.mair0);
    memcpy(&env->pmsav8.mair1, p, sizeof(env->pmsav8.mair1));
    p += sizeof(env->pmsav8.mair1);

    nr = cpu->sau_sregion;
    ARM_ENV_RESTORE(env->sau.rbar)
    ARM_ENV_RESTORE(env->sau.rlar)
    memcpy(&env->sau.rnr, p, sizeof(env->sau.rnr));
    p += sizeof(env->sau.rnr);
    same &= !memcmp(&env->sau.ctrl, p, sizeof(env->sau.ctrl));
    memcpy(&env->sau.ctrl, p, sizeof(env->sau.ctrl));
    p += sizeof(env->sau.ctrl);

#undef ARM_ENV_RESTORE

    if (!same) {
        tlb_flush(uc->cpu);
    }

    uc_arm_restore_breakpoints(cpu);
    /* for context register writes, which leave the hflags */
    arm_rebuild_hflags(env);
    return UC_ERR_OK;
}

static bool arm_insn_hook_validate(uint32_t insn_enum)
{
    // arm only supports wfi now
    if (insn_enum != UC_ARM_INS_WFI) {
        return false;
    }
    return true;
}

DEFAULT_VISIBILITY
void uc_init(struct uc_struct *uc)
{
    uc->reg_read = reg_read;
    uc->reg_write = reg_write;
    uc->reg_reset = reg_reset;
    uc->set_pc = arm_set_pc;
    uc->get_pc = arm_get_pc;
    uc->stop_interrupt = arm_stop_interrupt;
    uc->release = arm_release;
    uc->query = arm_query;
    uc->cpus_init = arm_cpus_init;
    uc->insn_hook_validate = arm_insn_hook_validate;
    uc->opcode_hook_invalidate = arm_opcode_hook_invalidate;
    uc->cpu_context_size = CONTEXT_COPYSIZE + CONTEXT_ZEROSIZE;
    uc->context_size = uc_arm_context_size;
    uc->context_save = uc_arm_context_save;
    uc->context_restore = uc_arm_context_restore;
    uc_common_init(uc);
}
