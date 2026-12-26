/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Guest state around Unicorn callbacks that continue a memory access.
 * Include after the target's cpu.h.
 * Copyright (c) 2026 NeverD contributors
 */
#ifndef UC_LIVE_STATE_H
#define UC_LIVE_STATE_H

#include "uc_priv.h"

/* Restoring the CPU state for a callback in the middle of a block also
 * rewrites state that the block's generated code keeps for itself until
 * the block ends: ARM's IT state, and MIPS's branch delay flags. If the
 * access then continues, the block needs its own state back, or the next
 * block is looked up, and translated, with the instruction's. */
#if defined(TARGET_ARM) || defined(TARGET_MIPS)
#define UC_HAS_LIVE_STATE 1
#endif

typedef struct UCLiveState {
#if defined(TARGET_ARM)
    uint32_t condexec_bits;
#elif defined(TARGET_MIPS)
    uint32_t hflags;
    target_ulong btarget;
#else
    char unused;
#endif
} UCLiveState;

static inline void uc_live_state_save(CPUArchState *env, UCLiveState *state)
{
#if defined(TARGET_ARM)
    state->condexec_bits = env->condexec_bits;
#elif defined(TARGET_MIPS)
    state->hflags = env->hflags;
    state->btarget = env->btarget;
#else
    (void)env;
    (void)state;
#endif
}

static inline void uc_live_state_load(CPUArchState *env,
                                      const UCLiveState *state)
{
#if defined(TARGET_ARM)
    env->condexec_bits = state->condexec_bits;
#elif defined(TARGET_MIPS)
    env->hflags = state->hflags;
    env->btarget = state->btarget;
#else
    (void)env;
    (void)state;
#endif
}

/* Whether the instruction is in the delay slot of a branch. A stop waits for
 * the end of it: the PC alone does not say that the branch is still to be
 * taken. Needs the state of the instruction. */
static inline bool uc_mid_sequence(CPUArchState *env)
{
#if defined(TARGET_MIPS)
    return (env->hflags & MIPS_HFLAG_BMASK) != 0;
#elif defined(TARGET_SPARC)
    return env->npc != env->pc + 4;
#else
    (void)env;
    return false;
#endif
}

/* For a C helper that has stored something, or has written a register that
 * it began with, and has more accesses to make: a stop that a hook asks for
 * waits for the end of the instruction from here on. */
static inline void uc_helper_changes(CPUArchState *env)
{
    env_cpu(env)->uc_helper_changed = true;
}

/* A run that a callback starts leaves its own such state behind, and more
 * of it: the condition of a branch, the instruction set. No register write
 * of the callback puts these back, and the block around it goes on with
 * them. LOAD gives it its own again. */
static inline void uc_block_state(CPUArchState *env,
                                  uint64_t state[UC_BLOCK_STATE_WORDS],
                                  bool load)
{
#if defined(TARGET_ARM)
    if (load) {
        env->condexec_bits = state[0];
        env->thumb = state[1];
    } else {
        state[0] = env->condexec_bits;
        state[1] = env->thumb;
    }
#elif defined(TARGET_MIPS)
    const uint32_t mask = MIPS_HFLAG_BMASK | MIPS_HFLAG_M16;

    if (load) {
        env->hflags = (env->hflags & ~mask) | (uint32_t)state[0];
        env->btarget = state[1];
        env->bcond = state[2];
    } else {
        state[0] = env->hflags & mask;
        state[1] = env->btarget;
        state[2] = env->bcond;
    }
#elif defined(TARGET_SPARC)
    if (load) {
        env->npc = state[0];
        env->cond = state[1];
    } else {
        state[0] = env->npc;
        state[1] = env->cond;
    }
#else
    (void)env;
    (void)state;
    (void)load;
#endif
}

/* Leave the block that called for the PC in the CPU state. */
QEMU_NORETURN void leave_for_new_pc(uc_engine *uc, uintptr_t retaddr);
/* Behind the callbacks of an access, with the state in front of the
 * instruction restored: leaves if one of them gave the run a new PC, or
 * stopped it where MAY_STOP allows that and the instruction can start over. */
void leave_at_hook(uc_engine *uc, CPUArchState *env, bool may_stop,
                   uintptr_t retaddr);

/* Whether the guest translates its own addresses. Its page tables can refuse
 * an access then, which writes its fault registers. */
static inline bool uc_guest_translates(CPUArchState *env)
{
#if defined(TARGET_I386)
    return (env->cr[0] & CR0_PG_MASK) || (env->hflags2 & HF2_NPT_MASK);
#elif defined(TARGET_M68K)
    return env->mmu.tcr & M68K_TCR_ENABLED;
#else
    return true;
#endif
}

#endif
