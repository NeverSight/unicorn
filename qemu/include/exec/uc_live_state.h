/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Guest state around Unicorn callbacks that continue a memory access.
 * Include after the target's cpu.h.
 * Copyright (c) 2026 NeverD contributors
 */
/* Modified by NeverD contributors, 2026-12-29: the result of INC and DEC on
 * top of other flags, conditional restart after a callback and retry
 * after a mapping repair. */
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

/* Whether the run ends here because it has executed as many instructions as
 * it may. One in a delay slot still belongs to it, and so does what EXECUTE
 * executes. The next one need not exist: nothing there is looked up, or
 * reported to a hook. Needs the state between two blocks, which a linked jump
 * does not write on its way. */
static inline bool uc_count_ends(CPUArchState *env)
{
#if defined(TARGET_S390X)
    if (env->ex_value) {
        return false;
    }
#endif
    return uc_count_reached(env->uc) && !uc_mid_sequence(env);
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
        const uc_engine *uc = env->uc;

        state[0] = env->condexec_bits;
        state[1] = env->thumb;
        /* what the callback has found, which it may have replaced */
        state[2] = uc->it_state_written >= 0 ? uc->it_state_before
                                             : env->condexec_bits;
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

/* x86, SPARC, s390x and m68k keep the operands of the last instruction that
 * set the flags, and the code of a block knows which operation they belong
 * to. A callback that writes the flags, be it the ones it has read, or that
 * starts a run and puts the registers back, leaves other operands for the
 * same flags. The block gets its own again. Memory hooks do not need this:
 * code translated with memory hooks or devices takes the flags from
 * the CPU state (uc_has_memory_callbacks). */
#if defined(TARGET_I386) || defined(TARGET_SPARC) ||                          \
    defined(TARGET_S390X) || defined(TARGET_M68K)
#define UC_HAS_LAZY_FLAGS 1
#endif

typedef struct UCLazyFlags {
#if defined(TARGET_I386)
    target_ulong dst, src, src2, inc;
    uint32_t op;
#elif defined(TARGET_SPARC)
    target_ulong dst, src, src2;
    uint32_t op, psr;
#ifdef TARGET_SPARC64
    uint32_t xcc;
#endif
#elif defined(TARGET_S390X)
    uint64_t dst, src, vr;
    uint32_t op;
#elif defined(TARGET_M68K)
    uint32_t op, x, n, v, c, z;
#else
    char unused;
#endif
} UCLazyFlags;

#ifdef UC_HAS_LAZY_FLAGS
#if defined(TARGET_I386)
#define UC_LAZY_FLAGS(X)                                                       \
    X(dst, cc_dst) X(src, cc_src) X(src2, cc_src2) X(inc, cc_inc)              \
    X(op, cc_op)
#elif defined(TARGET_SPARC64)
#define UC_LAZY_FLAGS(X)                                                       \
    X(dst, cc_dst) X(src, cc_src) X(src2, cc_src2) X(op, cc_op) X(psr, psr)    \
    X(xcc, xcc)
#elif defined(TARGET_SPARC)
#define UC_LAZY_FLAGS(X)                                                       \
    X(dst, cc_dst) X(src, cc_src) X(src2, cc_src2) X(op, cc_op) X(psr, psr)
#elif defined(TARGET_S390X)
#define UC_LAZY_FLAGS(X)                                                       \
    X(dst, cc_dst) X(src, cc_src) X(vr, cc_vr) X(op, cc_op)
#else
#define UC_LAZY_FLAGS(X)                                                       \
    X(op, cc_op) X(x, cc_x) X(n, cc_n) X(v, cc_v) X(c, cc_c) X(z, cc_z)
#endif
#define UC_LAZY_FLAGS_SAVE(field, name) flags->field = env->name;
#define UC_LAZY_FLAGS_LOAD(field, name) env->name = flags->field;
#define UC_LAZY_FLAGS_SAME(field, name) && env->name == flags->field

/* The flags. This may bring the operands into another form. */
uint64_t uc_lazy_flags_value(CPUArchState *env);
bool uc_lazy_flags_changed(CPUArchState *env, const UCLazyFlags *flags);
#endif

/* Leave the block that called for the PC in the CPU state. */
QEMU_NORETURN void leave_for_new_pc(uc_engine *uc, uintptr_t retaddr);
/* Restart before an access if the block cannot see the callback's flags.
 * RESTORED means that the fault or TLB handler already has guest state. */
void leave_to_begin_again(uc_engine *uc, uintptr_t retaddr, bool restored);
/* Behind the callbacks of an access, with the state in front of the
 * instruction restored: leaves if one of them gave the run a new PC, or
 * stopped it where MAY_STOP allows that and the instruction can start over.
 * True requests a retry after the caller has finished repairing a mapping. */
bool leave_at_hook(uc_engine *uc, CPUArchState *env, bool may_stop,
                   uintptr_t retaddr);

/* Modified by NeverD contributors, 2026-12-29: retain callback flags on faults. */
/* The caller has recorded the fault. A callback can replace both the PC
 * and the flags. Once the instruction has been restored, restoring its
 * lazy operation a second time would interpret the new flags as operands
 * of the old operation. Account for the exit without rewriting them.
 * Targets with live state still need to restore that state on a fault. */
static inline QEMU_NORETURN void uc_exit_failed_access(uc_engine *uc,
                                                       uintptr_t retaddr,
                                                       bool synced)
{
    bool keep = uc->skip_sync_pc_on_exit;

#ifdef UC_HAS_LAZY_FLAGS
    keep |= synced;
#endif
    cpu_exit(uc->cpu);
    if (keep) {
        leave_for_new_pc(uc, retaddr);
    }
    cpu_loop_exit_restore(uc->cpu, retaddr);
}

/* After the state has been synchronized for a callback. */
static inline void uc_lazy_flags_save(CPUArchState *env, UCLazyFlags *flags)
{
#ifdef UC_HAS_LAZY_FLAGS
    UC_LAZY_FLAGS(UC_LAZY_FLAGS_SAVE)
#else
    (void)env;
    (void)flags;
#endif
}

/* True when the callback changed the flags. The caller checks whether
 * this block can see them before resuming the access. */
static inline bool uc_lazy_flags_resume(CPUArchState *env,
                                        const UCLazyFlags *flags)
{
#ifdef UC_HAS_LAZY_FLAGS
    return !(true UC_LAZY_FLAGS(UC_LAZY_FLAGS_SAME)) &&
           uc_lazy_flags_changed(env, flags);
#else
    (void)env;
    (void)flags;
    return false;
#endif
}

/* Whether the guest's CPU can refuse an address that code is fetched from,
 * which writes its fault registers. Its page tables can, and in long mode x86
 * refuses an address that is not canonical without them. */
static inline bool uc_guest_can_refuse_code(CPUArchState *env)
{
#if defined(TARGET_I386)
    return (env->cr[0] & CR0_PG_MASK) || (env->hflags2 & HF2_NPT_MASK) ||
           (env->hflags & HF_LMA_MASK);
#elif defined(TARGET_M68K)
    return env->mmu.tcr & M68K_TCR_ENABLED;
#else
    return true;
#endif
}

/* A request for a block, uc_ctl_request_cache, that is under way at a level of
 * its own. Where the guest's CPU refuses the code, ENV takes back what that
 * wrote: it is the CPU as it was in front of the refusal, with what the hooks
 * of the request have done. */
struct uc_requested_fill {
    uint16_t level;
    void *env;
};

#ifdef TARGET_M68K
/* Its table of 65536 decoders, which nothing changes, is behind the rest. */
#define UC_REQUEST_ENV_SIZE offsetof(CPUArchState, opcode_table)
#else
#define UC_REQUEST_ENV_SIZE offsetof(CPUArchState, uc)
#endif

/* Whether a look-up of code is for a request. A run that a hook of the request
 * starts takes its faults itself. */
static inline bool uc_fill_is_for_request(CPUArchState *env)
{
    struct uc_requested_fill *request = env->uc->requested_fill;

    return unlikely(request) && request->level == env->uc->nested_level;
}

#endif
