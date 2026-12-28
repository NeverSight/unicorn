/*
 * Copyright (C) 2017, Emilio G. Cota <cota@braap.org>
 * Modified by NeverD contributors, 2026-12-19: counted x86 execution.
 * Modified by NeverD contributors, 2026-12-26: no block where a run ends.
 * Modified by NeverD contributors, 2026-12-28: tb_jmp_cache_get, and the
 * architecture of a counted run is known when this is compiled.
 *
 * License: GNU GPL, version 2 or later.
 *   See the COPYING file in the top-level directory.
 */
#ifndef EXEC_TB_LOOKUP_H
#define EXEC_TB_LOOKUP_H

#ifdef NEED_CPU_H
#include "cpu.h"
#else
#include "exec/poison.h"
#endif

#include "exec/exec-all.h"
#include "exec/tb-hash.h"

/* Never share translations between uncounted runs, block accounting
 * and instruction callbacks. This also applies to indirect successors. */
static inline uint32_t uc_count_cflags(const struct uc_struct *uc)
{
#ifdef TARGET_I386
    if (uc->emu_count) {
        return uc->count_hook ? CF_UC_COUNT_HOOK : CF_UC_COUNT;
    }
#endif
    return 0;
}

/* Whether the run ends at PC with nothing there looked up. Neither memory nor
 * the page tables need to have the address, since the guest does nothing
 * there. */
static inline bool uc_run_ends(struct uc_struct *uc, target_ulong pc)
{
    return unlikely(uc_addr_is_exit(uc, pc)) &&
           !(uc->hook_mask & UC_END_OBSERVERS);
}

/* The block that the jump cache has for a state, or NULL. The trace state is
 * no part of the question: no event is ever switched on. */
static inline TranslationBlock *
tb_jmp_cache_get(CPUState *cpu, uint32_t hash, target_ulong pc,
                 target_ulong cs_base, uint32_t flags, uint32_t cf_mask)
{
    TranslationBlock *tb = cpu->tb_jmp_cache[hash];

    if (likely(tb && tb->pc == pc && tb->cs_base == cs_base &&
               tb->flags == flags &&
               (tb_cflags(tb) & (CF_HASH_MASK | CF_INVALID)) == cf_mask)) {
        return tb;
    }
    return NULL;
}

/* Might cause an exception, so have a longjmp destination ready. There is no
 * block where the run ends: the dispatch ends it when it gets there. */
static inline TranslationBlock *
tb_lookup__cpu_state(CPUState *cpu, target_ulong *pc, target_ulong *cs_base,
                     uint32_t *flags, uint32_t cf_mask)
{
    CPUArchState *env = (CPUArchState *)cpu->env_ptr;
    TranslationBlock *tb;
    uint32_t hash;

    cpu_get_tb_cpu_state(env, pc, cs_base, flags);
    hash = tb_jmp_cache_hash_func(env->uc, *pc);
    cf_mask = (cf_mask & ~CF_CLUSTER_MASK) | CF_UC_CLUSTER;
    tb = tb_jmp_cache_get(cpu, hash, *pc, *cs_base, *flags, cf_mask);
    if (likely(tb)) {
        return tb;
    }
    if (uc_run_ends(cpu->uc, *pc)) {
        return NULL;
    }
    tb = tb_htable_lookup(cpu, *pc, *cs_base, *flags, cf_mask);
    if (tb == NULL) {
        return NULL;
    }
    cpu_tb_jmp_cache_set(cpu, hash, tb);
    return tb;
}

#endif /* EXEC_TB_LOOKUP_H */
