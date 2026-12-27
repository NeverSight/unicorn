/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Coprocessor registers the Unicorn register API can access.
 * Include after the target's cpu.h.
 * Copyright (c) 2026 NeverD contributors
 */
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

/* The registers of the breakpoints and the watchpoints. */
static inline bool uc_arm_cp_reg_debug(const ARMCPRegInfo *ri)
{
    return ri->fieldoffset >= offsetof(CPUARMState, cp15.dbgbvr) &&
           ri->fieldoffset < offsetof(CPUARMState, cp15.mdscr_el1);
}

/* Stores a value without what else a write of the guest does. A breakpoint or
 * a watchpoint is armed by that write, or disarmed, and is by this one. */
static inline void uc_arm_cp_reg_write(CPUARMState *env, const ARMCPRegInfo *ri,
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

/* The special register a type names, if any: ARM_CP_NZCV and so on. */
static inline int uc_arm_cp_reg_special(const ARMCPRegInfo *ri)
{
    return ri->type & ~(ARM_CP_FLAG_MASK & ~ARM_CP_SPECIAL);
}

#endif
