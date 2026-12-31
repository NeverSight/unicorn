/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Coprocessor registers the Unicorn register API can access.
 * Include after the target's cpu.h.
 * Copyright (c) 2026 NeverD contributors
 */
/* Modified by NeverD contributors, 2026-12-31:
 * avoid rebuilding an empty set of breakpoints on context restore. */
#ifndef UC_ARM_CP_REG_H
#define UC_ARM_CP_REG_H

/* The register API reads a coprocessor register through its constant, an
 * accessor or its field in the CPU state, and writes one through an
 * accessor or its field. A special register is an operation, or state that
 * the translator computes: it has none of these. Without them a raw access
 * would use offset 0 of the CPU state, which holds R0. */
static inline bool uc_arm_cp_reg_readable(const ARMCPRegInfo *ri)
{
    if (ri->type & ARM_CP_CONST) {
        return true;
    }
    if (ri->type & ARM_CP_SPECIAL) {
        return false;
    }
    return ri->raw_readfn || ri->readfn || ri->fieldoffset;
}

static inline bool uc_arm_cp_reg_writable(const ARMCPRegInfo *ri)
{
    if (ri->type & (ARM_CP_CONST | ARM_CP_SPECIAL)) {
        return false;
    }
    return ri->raw_writefn || ri->writefn || ri->fieldoffset;
}

/* The breakpoint list and its handles belong to the live CPU. A restore
 * can add the first breakpoint or remove the last one. When the list is
 * empty and no restored control enables a breakpoint, there is no work. */
static inline void uc_arm_restore_breakpoints(ARMCPU *cpu)
{
    const CPUARMState *env = &cpu->env;
    uint64_t controls = 0;

    for (size_t i = 0; i < ARRAY_SIZE(env->cp15.dbgbcr); i++) {
        controls |= env->cp15.dbgbcr[i];
    }
    /* Bit zero is the enable bit in each DBGBCR. */
    if (!QTAILQ_EMPTY(&CPU(cpu)->breakpoints) || (controls & 1)) {
        hw_breakpoint_update_all(cpu);
    }
}

/* The registers of the breakpoints and the watchpoints. */
static inline bool uc_arm_cp_reg_debug(const ARMCPRegInfo *ri)
{
    return ri->fieldoffset >= offsetof(CPUARMState, cp15.dbgbvr) &&
           ri->fieldoffset < offsetof(CPUARMState, cp15.mdscr_el1);
}

/* The registers that a translation depends on, beside the mode of the CPU and
 * the regions of a protection unit. */
#define UC_ARM_TRANSLATION_REGS(REG)                                           \
    REG(cp15.sctlr_el)                                                         \
    REG(cp15.ttbr0_el)                                                         \
    REG(cp15.ttbr1_el)                                                         \
    REG(cp15.vttbr_el2)                                                        \
    REG(cp15.tcr_el)                                                           \
    REG(cp15.vtcr_el2)                                                         \
    REG(cp15.dacr_ns)                                                          \
    REG(cp15.dacr_s)                                                           \
    REG(cp15.pmsav5_data_ap)                                                   \
    REG(cp15.pmsav5_insn_ap)                                                   \
    REG(cp15.hcr_el2)                                                          \
    REG(cp15.scr_el3)                                                          \
    REG(cp15.c6_region)                                                        \
    REG(cp15.mair_el)                                                          \
    REG(cp15.fcseidr_ns)                                                       \
    REG(cp15.fcseidr_s)                                                        \
    REG(cp15.contextidr_el)

static inline bool uc_arm_same_translation(const CPUARMState *a,
                                           const CPUARMState *b)
{
#define SAME(field) UC_SAME_FIELD(a, b, field) &&
    return UC_ARM_TRANSLATION_REGS(SAME) true;
#undef SAME
}

static inline bool uc_arm_cp_reg_translates(const ARMCPRegInfo *ri)
{
#define HAS(field)                                                             \
    (ri->fieldoffset >= offsetof(CPUARMState, field) &&                        \
     ri->fieldoffset <                                                         \
         offsetof(CPUARMState, field) + sizeof(((CPUARMState *)0)->field)) ||
    return UC_ARM_TRANSLATION_REGS(HAS) false;
#undef HAS
}

static inline uint64_t uc_arm_cp_reg_field(CPUARMState *env,
                                           const ARMCPRegInfo *ri)
{
    return cpreg_field_is_64bit(ri) ? CPREG_FIELD64(env, ri)
                                    : CPREG_FIELD32(env, ri);
}

/* Stores a value without what else a write of the guest does. A breakpoint or
 * a watchpoint is armed by that write, or disarmed, and is by this one. */
static inline void uc_arm_cp_reg_store(CPUARMState *env, const ARMCPRegInfo *ri,
                                       uint64_t value)
{
    if (ri->writefn && (!ri->raw_writefn || uc_arm_cp_reg_debug(ri))) {
        ri->writefn(env, ri, value);
    } else if (ri->raw_writefn) {
        ri->raw_writefn(env, ri, value);
    } else if (cpreg_field_is_64bit(ri)) {
        CPREG_FIELD64(env, ri) = value;
    } else {
        CPREG_FIELD32(env, ri) = value;
    }
}

static inline void uc_arm_cp_reg_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                       uint64_t value)
{
    const bool translates = uc_arm_cp_reg_translates(ri);
    const uint64_t before = translates ? uc_arm_cp_reg_field(env, ri) : 0;

    uc_arm_cp_reg_store(env, ri, value);
    if (translates && uc_arm_cp_reg_field(env, ri) != before) {
        tlb_flush(env_cpu(env));
    }
}

/* The special register a type names, if any: ARM_CP_NZCV and so on. */
static inline int uc_arm_cp_reg_special(const ARMCPRegInfo *ri)
{
    return ri->type & ~(ARM_CP_FLAG_MASK & ~ARM_CP_SPECIAL);
}

#endif
