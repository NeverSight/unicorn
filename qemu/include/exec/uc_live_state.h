/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Guest state around Unicorn callbacks that continue a memory access.
 * Include after the target's cpu.h.
 * Copyright (c) 2026 NeverD contributors
 */
#ifndef UC_LIVE_STATE_H
#define UC_LIVE_STATE_H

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

#endif
