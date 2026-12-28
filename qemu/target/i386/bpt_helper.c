/*
 *  i386 breakpoint helpers
 *
 *  Copyright (c) 2003 Fabrice Bellard
 *  Modified by NeverD contributors, 2026-12-24: a single-step trap ends
 *  what STI has held back. A context restore takes the breakpoints of the
 *  debug registers down and arms them again, and a debug register written
 *  through the register API keeps its breakpoint in step.
 *  Modified by NeverD contributors, 2026-12-28: the faults of MOV to and from
 *  debug registers in the order of the processor, DR7.GD, reserved bits,
 *  enabled breakpoints in DR6; breakpoints are linear addresses, RF holds one
 *  back.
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
#include "cpu.h"
#include "exec/exec-all.h"
#include "exec/helper-proto.h"


static inline bool hw_local_breakpoint_enabled(unsigned long dr7, int index)
{
    return (dr7 >> (index * 2)) & 1;
}

static inline bool hw_global_breakpoint_enabled(unsigned long dr7, int index)
{
    return (dr7 >> (index * 2)) & 2;

}
static inline bool hw_breakpoint_enabled(unsigned long dr7, int index)
{
    return hw_global_breakpoint_enabled(dr7, index) ||
           hw_local_breakpoint_enabled(dr7, index);
}

static inline int hw_breakpoint_type(unsigned long dr7, int index)
{
    return (dr7 >> (DR7_TYPE_SHIFT + (index * 4))) & 3;
}

static inline int hw_breakpoint_len(unsigned long dr7, int index)
{
    int len = ((dr7 >> (DR7_LEN_SHIFT + (index * 4))) & 3);
    return (len == 2) ? 8 : len + 1;
}

static int hw_breakpoint_insert(CPUX86State *env, int index)
{
    CPUState *cs = env_cpu(env);
    target_ulong dr7 = env->dr[7];
    target_ulong drN = env->dr[index];
    int err = 0;

    switch (hw_breakpoint_type(dr7, index)) {
    case DR7_TYPE_BP_INST:
        if (hw_breakpoint_enabled(dr7, index)) {
            err = cpu_breakpoint_insert(cs, drN, BP_CPU,
                                        &env->cpu_breakpoint[index]);
        }
        break;

    case DR7_TYPE_IO_RW:
        /* Notice when we should enable calls to bpt_io.  */
        return hw_breakpoint_enabled(env->dr[7], index)
               ? HF_IOBPT_MASK : 0;

    case DR7_TYPE_DATA_WR:
        if (hw_breakpoint_enabled(dr7, index)) {
            err = cpu_watchpoint_insert(cs, drN,
                                        hw_breakpoint_len(dr7, index),
                                        BP_CPU | BP_MEM_WRITE,
                                        &env->cpu_watchpoint[index]);
        }
        break;

    case DR7_TYPE_DATA_RW:
        if (hw_breakpoint_enabled(dr7, index)) {
            err = cpu_watchpoint_insert(cs, drN,
                                        hw_breakpoint_len(dr7, index),
                                        BP_CPU | BP_MEM_ACCESS,
                                        &env->cpu_watchpoint[index]);
        }
        break;
    }
    if (err) {
        env->cpu_breakpoint[index] = NULL;
    }
    return 0;
}

static void hw_breakpoint_remove(CPUX86State *env, int index)
{
    CPUState *cs = env_cpu(env);

    switch (hw_breakpoint_type(env->dr[7], index)) {
    case DR7_TYPE_BP_INST:
        if (env->cpu_breakpoint[index]) {
            cpu_breakpoint_remove_by_ref(cs, env->cpu_breakpoint[index]);
            env->cpu_breakpoint[index] = NULL;
        }
        break;

    case DR7_TYPE_DATA_WR:
    case DR7_TYPE_DATA_RW:
        if (env->cpu_breakpoint[index]) {
            cpu_watchpoint_remove_by_ref(cs, env->cpu_watchpoint[index]);
            env->cpu_breakpoint[index] = NULL;
        }
        break;

    case DR7_TYPE_IO_RW:
        /* HF_IOBPT_MASK cleared elsewhere.  */
        break;
    }
}

/* A context restore replaces the debug registers as a whole, and with them
 * the pointers to the breakpoints they have armed. Those breakpoints are
 * objects of this engine: the pointers a context carries are those of the
 * moment it was saved, and may have been freed since.
 *
 * cpu_x86_drop_breakpoints takes down what the registers have armed, before
 * the state is replaced. cpu_x86_arm_breakpoints arms what the state put in
 * place enables. */
void cpu_x86_drop_breakpoints(CPUX86State *env)
{
    int i;

    for (i = 0; i < DR7_MAX_BP; i++) {
        hw_breakpoint_remove(env, i);
    }
}

void cpu_x86_arm_breakpoints(CPUX86State *env)
{
    int iobpt = 0;
    int i;

    for (i = 0; i < DR7_MAX_BP; i++) {
        env->cpu_breakpoint[i] = NULL;
        iobpt |= hw_breakpoint_insert(env, i);
    }
    env->hflags = (env->hflags & ~HF_IOBPT_MASK) | iobpt;
}

/* A debug register written through the register API, as MOV DR writes it
 * but for the faults: DR0-DR3 move the breakpoint they have armed, and DR7
 * arms and disarms. A register written behind the back of its breakpoint
 * left it at the old address, and with the type bits of an armed one
 * changed the object was taken for one of another kind when it was freed. */
void cpu_x86_write_dr(CPUX86State *env, int reg, target_ulong value)
{
    switch (reg) {
    case 0: case 1: case 2: case 3:
        if (env->cpu_breakpoint[reg]) {
            hw_breakpoint_remove(env, reg);
            env->dr[reg] = value;
            hw_breakpoint_insert(env, reg);
        } else {
            env->dr[reg] = value;
        }
        break;
    case 7:
        cpu_x86_update_dr7(env, value);
        break;
    default:
        env->dr[reg] = x86_dr_value(env, reg, value);
        break;
    }
}

void cpu_x86_update_dr7(CPUX86State *env, uint32_t new_dr7)
{
    target_ulong old_dr7 = env->dr[7];
    int iobpt = 0;
    int i;

    new_dr7 = x86_dr_value(env, 7, new_dr7);

    /* If nothing is changing except the global/local enable bits,
       then we can make the change more efficient.  */
    if (((old_dr7 ^ new_dr7) & ~0xff) == 0) {
        /* Fold the global and local enable bits together into the
           global fields, then xor to show which registers have
           changed collective enable state.  */
        int mod = ((old_dr7 | old_dr7 * 2) ^ (new_dr7 | new_dr7 * 2)) & 0xff;

        for (i = 0; i < DR7_MAX_BP; i++) {
            if ((mod & (2 << i * 2)) && !hw_breakpoint_enabled(new_dr7, i)) {
                hw_breakpoint_remove(env, i);
            }
        }
        env->dr[7] = new_dr7;
        for (i = 0; i < DR7_MAX_BP; i++) {
            if (mod & (2 << i * 2) && hw_breakpoint_enabled(new_dr7, i)) {
                iobpt |= hw_breakpoint_insert(env, i);
            } else if (hw_breakpoint_type(new_dr7, i) == DR7_TYPE_IO_RW
                       && hw_breakpoint_enabled(new_dr7, i)) {
                iobpt |= HF_IOBPT_MASK;
            }
        }
    } else {
        for (i = 0; i < DR7_MAX_BP; i++) {
            hw_breakpoint_remove(env, i);
        }
        env->dr[7] = new_dr7;
        for (i = 0; i < DR7_MAX_BP; i++) {
            iobpt |= hw_breakpoint_insert(env, i);
        }
    }

    env->hflags = (env->hflags & ~HF_IOBPT_MASK) | iobpt;
}

static bool check_hw_breakpoints(CPUX86State *env, bool force_dr6_update)
{
    /* RF holds back the breakpoint at the next instruction. */
    const bool resumes = env->eflags & RF_MASK;
    const target_ulong at = x86_code_address(env);
    target_ulong dr6;
    int reg;
    bool hit_enabled = false;

    dr6 = env->dr[6] & ~0xf;
    for (reg = 0; reg < DR7_MAX_BP; reg++) {
        bool bp_match = false;
        bool wp_match = false;

        switch (hw_breakpoint_type(env->dr[7], reg)) {
        case DR7_TYPE_BP_INST:
            if (env->dr[reg] == at && !resumes) {
                bp_match = true;
            }
            break;
        case DR7_TYPE_DATA_WR:
        case DR7_TYPE_DATA_RW:
            if (env->cpu_watchpoint[reg] &&
                env->cpu_watchpoint[reg]->flags & BP_WATCHPOINT_HIT) {
                wp_match = true;
            }
            break;
        case DR7_TYPE_IO_RW:
            break;
        }
        /* Those that are not enabled may be reported, too, says Intel's
         * manual. AMD's does not allow it, and Intel's processors do not. */
        if ((bp_match || wp_match) && hw_breakpoint_enabled(env->dr[7], reg)) {
            dr6 |= 1ULL << reg;
            hit_enabled = true;
        }
    }

    if (hit_enabled || force_dr6_update) {
        env->dr[6] = dr6;
    }

    return hit_enabled;
}

void breakpoint_handler(CPUState *cs)
{
    X86CPU *cpu = X86_CPU(cs);
    CPUX86State *env = &cpu->env;
    CPUBreakpoint *bp;

    if (cs->watchpoint_hit) {
        if (cs->watchpoint_hit->flags & BP_CPU) {
            cs->watchpoint_hit = NULL;
            if (check_hw_breakpoints(env, false)) {
                raise_exception(env, EXCP01_DB);
            } else {
                cpu_loop_exit_noexc(cs);
            }
        }
    } else {
        QTAILQ_FOREACH(bp, &cs->breakpoints, entry) {
            if (bp->pc == x86_code_address(env)) {
                if (bp->flags & BP_CPU) {
                    check_hw_breakpoints(env, true);
                    raise_exception(env, EXCP01_DB);
                }
                break;
            }
        }
    }
}

void helper_single_step(CPUX86State *env)
{
    check_hw_breakpoints(env, true);
    env->dr[6] |= DR6_BS;
    /* The trap ends what STI has held back. Left standing, it made a load
     * of SS after the trap look like the second of two such loads, which
     * does not hold its own trap back. */
    env->hflags &= ~HF_INHIBIT_IRQ_MASK;
    raise_exception(env, EXCP01_DB);
}

void helper_rechecking_single_step(CPUX86State *env)
{
    if ((env->eflags & TF_MASK) != 0) {
        helper_single_step(env);
    }
}

/* What refuses a MOV to or from a debug register at any privilege level, in
 * the order of the processor: #UD for DR4 and DR5 with CR4.DE, then #DB for
 * all of them with DR7.GD, then #GP outside of level 0. Without CR4.DE DR4
 * and DR5 are DR6 and DR7: returns the register that is meant. */
static int x86_check_dr(CPUX86State *env, int reg, uintptr_t retaddr)
{
    if (reg == 4 || reg == 5) {
        if (env->cr[4] & CR4_DE_MASK) {
            raise_exception_ra(env, EXCP06_ILLOP, retaddr);
        }
        reg += 2;
    }
    if (env->dr[7] & DR7_GD) {
        env->dr[6] = (env->dr[6] & ~0xf) | DR6_BD;
        raise_exception_ra(env, EXCP01_DB, retaddr);
    }
    if (env->hflags & HF_CPL_MASK) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, retaddr);
    }
    return reg;
}

void helper_set_dr(CPUX86State *env, int reg, target_ulong t0)
{
    const int meant = x86_check_dr(env, reg, GETPC());

    if (meant >= 6 && (uint64_t)t0 >> 32) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, GETPC());
    }
    cpu_svm_check_intercept_param(env, SVM_EXIT_WRITE_DR0 + reg, 0, GETPC());
    cpu_x86_write_dr(env, meant, t0);
}

target_ulong helper_get_dr(CPUX86State *env, int reg)
{
    const int meant = x86_check_dr(env, reg, GETPC());

    cpu_svm_check_intercept_param(env, SVM_EXIT_READ_DR0 + reg, 0, GETPC());
    return env->dr[meant];
}

/* Check if Port I/O is trapped by a breakpoint.  */
void helper_bpt_io(CPUX86State *env, uint32_t port,
                   uint32_t size, target_ulong next_eip)
{
    target_ulong dr7 = env->dr[7];
    int i, hit = 0;

    for (i = 0; i < DR7_MAX_BP; ++i) {
        if (hw_breakpoint_type(dr7, i) == DR7_TYPE_IO_RW
            && hw_breakpoint_enabled(dr7, i)) {
            int bpt_len = hw_breakpoint_len(dr7, i);
            if (port + size - 1 >= env->dr[i]
                && port <= env->dr[i] + bpt_len - 1) {
                hit |= 1 << i;
            }
        }
    }

    if (hit) {
        env->dr[6] = (env->dr[6] & ~0xf) | hit;
        env->eip = next_eip;
        raise_exception(env, EXCP01_DB);
    }
}
