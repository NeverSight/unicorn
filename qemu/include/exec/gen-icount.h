/* Modified by NeverD contributors, 2026-12-19: x86 block entry checks. */
/* Modified by NeverD contributors, 2026-12-25: the checks at the start of a
 * block, on every target.
 * Modified by NeverD contributors, 2026-12-29: the question at the start of a
 * block is one operation. */
#ifndef GEN_ICOUNT_H
#define GEN_ICOUNT_H

#include "qemu/timer.h"

/* Helpers for instruction counting code generation.  */

static inline void gen_io_start(TCGContext *tcg_ctx)
{
    TCGv_i32 tmp = tcg_const_i32(tcg_ctx, 1);
    tcg_gen_st_i32(tcg_ctx, tmp, tcg_ctx->cpu_env,
                   offsetof(ArchCPU, parent_obj.can_do_io) -
                   offsetof(ArchCPU, env));
    tcg_temp_free_i32(tcg_ctx, tmp);
}

/*
 * cpu->can_do_io is cleared automatically at the beginning of
 * each translation block.  The cost is minimal and only paid
 * for -icount, plus it would be very easy to forget doing it
 * in the translator.  Therefore, backends only need to call
 * gen_io_start.
 */
static inline void gen_io_end(TCGContext *tcg_ctx)
{
    TCGv_i32 tmp = tcg_const_i32(tcg_ctx, 0);
    tcg_gen_st_i32(tcg_ctx, tmp, tcg_ctx->cpu_env,
                   offsetof(ArchCPU, parent_obj.can_do_io) -
                   offsetof(ArchCPU, env));
    tcg_temp_free_i32(tcg_ctx, tmp);
}

/* A block can begin in a delay slot, when its branch ends a page or the count
 * of a run. The state that is part of its key tells. */
static inline bool gen_tb_in_delay_slot(const TranslationBlock *tb)
{
#if defined(TARGET_SPARC)
    return tb->cs_base != (target_ulong)(tb->pc + 4);
#elif defined(TARGET_MIPS)
    return (tb->flags & MIPS_HFLAG_BMASK) != 0;
#else
    return false;
#endif
}

static inline void gen_tb_start(TCGContext *tcg_ctx, TranslationBlock *tb)
{
    TCGv pc = tcg_const_tl(tcg_ctx, tb->pc);

    if (gen_tb_in_delay_slot(tb)) {
        gen_helper_check_slot_entry(tcg_ctx, tcg_ctx->cpu_env, pc);
    } else {
        gen_helper_check_entry(tcg_ctx, tcg_ctx->cpu_env, pc);
    }
    tcg_temp_free(tcg_ctx, pc);
}

/* Behind the callbacks that were told of the block, where gen_tb_start has
 * asked in front of them. */
static inline void gen_tb_reported(TCGContext *tcg_ctx, TranslationBlock *tb)
{
    if (gen_tb_in_delay_slot(tb)) {
        gen_tb_start(tcg_ctx, tb);
    } else {
        TCGv pc = tcg_const_tl(tcg_ctx, tb->pc);

        gen_helper_check_reported(tcg_ctx, tcg_ctx->cpu_env, pc);
        tcg_temp_free(tcg_ctx, pc);
    }
}

static inline void gen_tb_end(TCGContext *tcg_ctx, TranslationBlock *tb, int num_insns)
{
    if (tb_cflags(tb) & CF_USE_ICOUNT) {
        /* Update the num_insn immediate parameter now that we know
         * the actual insn count.  */
        tcg_set_insn_param(tcg_ctx->icount_start_insn, 1, num_insns);
    }

    /* Nothing comes here behind an exit. */
    switch (tcg_last_op(tcg_ctx)->opc) {
    case INDEX_op_exit_tb:
    case INDEX_op_goto_ptr:
        break;
    default:
        tcg_gen_exit_tb(tcg_ctx, tb, TB_EXIT_REQUESTED);
        break;
    }
}

#endif
