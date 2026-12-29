/*
 * Generic intermediate code generation.
 * Modified by NeverD contributors, 2026-12-22: trace invalidation at mutation,
 * block instruction counts and the state a faulting translation leaves.
 * Modified by NeverD contributors, 2026-12-24: an x86 block with a run's end
 * in it asks at each entry whether its address still ends the run.
 * Modified by NeverD contributors, 2026-12-25: a block where the run ends is
 * not reported to the block hooks, nor is the target of an EXECUTE.
 * Modified by NeverD contributors, 2026-12-26: nor is a block behind the last
 * instruction of a counted run.
 * Modified by NeverD contributors, 2026-12-27: a block covers what the decoder
 * has judged its last instruction by, and ends in front of code that a part of
 * its page forbids.
 * Modified by NeverD contributors, 2026-12-29: blocks write themselves down
 * for hooks of new edges; a page of code is opened once.
 *
 * Copyright (C) 2016-2017 Lluís Vilanova <vilanova@ac.upc.edu>
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "tcg/tcg.h"
#include "tcg/tcg-op.h"
#include "exec/exec-all.h"
#include "exec/gen-icount.h"
#include "exec/translator.h"

#include <uc_priv.h>

/* Pairs with tcg_clear_temp_count.
   To be called by #TranslatorOps.{translate_insn,tb_stop} if
   (1) the target is sufficiently clean to support reporting,
   (2) as and when all temporaries are known to be consumed.
   For most targets, (2) is at the end of translate_insn.  */
void translator_loop_temp_check(DisasContextBase *db)
{
#if 0
    if (tcg_check_temp_count()) {
        qemu_log("warning: TCG temporary leaks before "
                 TARGET_FMT_lx "\n", db->pc_next);
    }
#endif
}

/* A block in a delay slot is reported to every hook, whichever of them asks
 * for a stop: it runs before the stop. */
static inline int block_hook_flags(const TranslationBlock *tb)
{
    return gen_tb_in_delay_slot(tb) ? UC_HOOK_FLAG_STOP_WAITS : 0;
}

/* Report the block to UC_HOOK_BLOCK_ICOUNT. Out of line so that the
 * translation loop keeps its code: few runs count instructions per block.
 * Returns false if no such hook covers the block, else stores the op after
 * which the call's instruction count is patched. */
static QEMU_NOINLINE bool gen_block_icount(const TranslatorOps *ops,
                                           DisasContextBase *db,
                                           CPUState *cpu, bool synced,
                                           TCGOp **prev_op)
{
    struct uc_struct *uc = (struct uc_struct *)cpu->uc;
    TCGContext *tcg_ctx = uc->tcg_ctx;

    if (!HOOK_EXISTS_BOUNDED(uc, UC_HOOK_BLOCK_ICOUNT, db->tb->pc)) {
        return false;
    }
    if (!synced) {
        ops->pc_sync(db, cpu);
    }
    *prev_op = tcg_last_op(tcg_ctx);
    gen_uc_tracecode(tcg_ctx, 0xf8f8f8f9,
                     UC_HOOK_BLOCK_ICOUNT_IDX | block_hook_flags(db->tb), uc,
                     db->pc_first);
    return true;
}

/* Patch the call gen_block_icount made with the block's instruction count.
 * A block that reaches the run's end counts the halt there, which no guest
 * instruction runs. */
static QEMU_NOINLINE void patch_block_icount(TCGContext *tcg_ctx,
                                             TCGOp *prev_op,
                                             const TranslationBlock *tb)
{
    TCGOp *tcg_op = prev_op ? QTAILQ_NEXT(prev_op, link)
                            : QTAILQ_FIRST(&tcg_ctx->ops);
    tcg_op->args[1] = tb->icount - ((tb_cflags(tb) & CF_UC_EXIT) != 0);
}

/* The target of an s390x EXECUTE has a block to itself. It is part of the
 * instruction the block before it ended with, and has its address. */
static inline bool finishes_instruction(const TranslationBlock *tb)
{
#ifdef TARGET_S390X
    return tb->cs_base != 0;
#else
    return false;
#endif
}

/* A block can leave by longjmp even before the first edge hook is
 * installed. Record each entry after the stop checks. The code buffer
 * has a 32-bit size, so one store of an immediate suffices on x86. */
static inline void gen_note_tb(TCGContext *tcg_ctx, TranslationBlock *tb)
{
    uint32_t offset = tcg_tb_offset(tcg_ctx, (uintptr_t)tb);
    TCGv_i32 note = tcg_const_i32(tcg_ctx, offset);

    tcg_gen_st_i32(tcg_ctx, note, tcg_ctx->cpu_env,
                   offsetof(ArchCPU, parent_obj.last_tb_offset) -
                   offsetof(ArchCPU, env));
    tcg_temp_free_i32(tcg_ctx, note);
}

void translator_loop(const TranslatorOps *ops, DisasContextBase *db,
                     CPUState *cpu, TranslationBlock *tb, int max_insns)
{
    int bp_insn = 0;
    struct uc_struct *uc = (struct uc_struct *)cpu->uc;
    TCGContext *tcg_ctx = uc->tcg_ctx;
    TCGOp *prev_op = NULL;
    TCGOp *prev_icount_op = NULL;
    bool block_hook = false;
    bool icount_hook = false;
    bool asked;
    /* The x86 budget helper must reject an oversized block before a
     * callback can see it. It delivers the accepted block itself. */
    const bool reported =
        !(tb_cflags(tb) & CF_UC_COUNT) && !finishes_instruction(tb);
#ifdef TARGET_PROTECTS_SUBPAGES
    bool in_parts;
#endif
#ifdef UC_X86_BAKED_EXIT_CHECK
    TCGOp *baked_prev, *baked_last;
#endif

    /* What the last translation knew of its page, which a fault can have
     * ended, holds no more. */
    tcg_ctx->code_page.size = 0;

    /* Initialize DisasContext */
    db->tb = tb;
    db->pc_first = tb->pc;
    db->pc_next = db->pc_first;
    db->is_jmp = DISAS_NEXT;
    db->num_insns = 0;
    db->max_insns = max_insns;
    db->singlestep_enabled = cpu->singlestep_enabled;
    db->code_end = db->pc_first;

    ops->init_disas_context(db, cpu);
    tcg_debug_assert(db->is_jmp == DISAS_NEXT);  /* no early exit */

    /* A fault while fetching code can have ended the last translation in
     * the middle of an instruction. */
    tcg_ctx->in_delay_slot = false;
    tcg_ctx->code_read = db->pc_first;
    tcg_ctx->insn_loads = false;
    tcg_ctx->insn_changed = false;
    tcg_ctx->insn_first_op = NULL;
    tcg_ctx->stop_check = false;

    /* Reset the temp count so that we can identify leaks */
    tcg_clear_temp_count();

#ifdef UC_X86_BAKED_EXIT_CHECK
    /* In front of everything else: the question a block with a run's end
     * in it asks at each entry. Where the block turns out to have none,
     * both operations are taken out again below. */
    baked_prev = tcg_last_op(tcg_ctx);
    {
        TCGv exit = tcg_const_tl(tcg_ctx, 0);
        gen_helper_x86_check_baked_exit(tcg_ctx, tcg_ctx->cpu_env, exit);
        tcg_temp_free(tcg_ctx, exit);
    }
    baked_last = tcg_last_op(tcg_ctx);
#endif

    /* Unicorn: early check to see if the address of this block is
     * the "run until" address. */
    if (uc_addr_is_exit(uc, tb->pc)) {
        // This should catch that instruction is at the end
        // and generate appropriate halting code.
        gen_tb_start(tcg_ctx, db->tb);
        ops->tb_start(db, cpu);
        db->num_insns++;
        ops->insn_start(db, cpu);
        ops->translate_insn(db, cpu);
        goto _end_loop;
    }

    /* A cached block can begin where a later run ends. That run does not
     * enter it: ask before the block is reported. The callbacks may stop
     * the run, so ask for that again behind them. */
    asked = reported && (HOOK_EXISTS_BOUNDED(uc, UC_HOOK_BLOCK, tb->pc) ||
                         HOOK_EXISTS_BOUNDED(uc, UC_HOOK_BLOCK_ICOUNT, tb->pc));
    if (asked) {
        if (uc->count_hook && !gen_tb_in_delay_slot(tb)) {
            gen_helper_check_count(tcg_ctx, tcg_ctx->cpu_env);
        }
        gen_tb_start(tcg_ctx, tb);
    }

    /* Unicorn: trace this block on request
     * Only hook this block if it is not broken from previous translation due to
     * full translation cache
     */
    if (reported && HOOK_EXISTS_BOUNDED(uc, UC_HOOK_BLOCK, tb->pc)) {
        ops->pc_sync(db, cpu);
        prev_op = tcg_last_op(tcg_ctx);
        block_hook = true;
        gen_uc_tracecode(tcg_ctx, 0xf8f8f8f8,
                         UC_HOOK_BLOCK_IDX | block_hook_flags(tb), uc,
                         db->pc_first);
    }
    /* uc_hook_add keeps the two kinds apart, but a deleted block hook can
     * remain in its list until the run ends. */
    if (unlikely(uc->hook_mask & UC_HOOK_BIT(BLOCK_ICOUNT)) && reported) {
        icount_hook =
            gen_block_icount(ops, db, cpu, block_hook, &prev_icount_op);
    }

    // tcg_dump_ops(tcg_ctx, false, "translator loop");

    /* Start translating.  */
    if (asked) {
        gen_tb_reported(tcg_ctx, db->tb);
    } else {
        gen_tb_start(tcg_ctx, db->tb);
    }
    gen_note_tb(tcg_ctx, tb);
    // tcg_dump_ops(tcg_ctx, false, "tb start");

    ops->tb_start(db, cpu);
    // tcg_dump_ops(tcg_ctx, false, "tb start 2");
#ifdef TARGET_PROTECTS_SUBPAGES
    in_parts = uc_code_in_parts(cpu->env_ptr, db->pc_first);
#endif

    tcg_debug_assert(db->is_jmp == DISAS_NEXT);  /* no early exit */

    while (true) {
        db->num_insns++;
        db->insn_ops = tcg_last_op(tcg_ctx);

        ops->insn_start(db, cpu);
        tcg_debug_assert(db->is_jmp == DISAS_NEXT);  /* no early exit */
#ifndef TARGET_S390X
        /* Its translator starts an instruction once it knows the length. */
        uc_insn_start(tcg_ctx);
#endif

        /* Pass breakpoint hits to target for further processing */
        if (!db->singlestep_enabled
            && unlikely(!QTAILQ_EMPTY(&cpu->breakpoints))) {
            CPUBreakpoint *bp;
            QTAILQ_FOREACH(bp, &cpu->breakpoints, entry) {
                if (bp->pc == db->pc_next) {
                    if (ops->breakpoint_check(db, cpu, bp)) {
                        bp_insn = 1;
                        break;
                    }
                }
            }
            /* The breakpoint_check hook may use DISAS_TOO_MANY to indicate
               that only one more instruction is to be executed.  Otherwise
               it should use DISAS_NORETURN when generating an exception,
               but may use a DISAS_TARGET_* value for Something Else.  */
            if (db->is_jmp > DISAS_TOO_MANY) {
                break;
            }
        }

        /* Disassemble one instruction.  The translate_insn hook should
           update db->pc_next and db->is_jmp to indicate what should be
           done next -- either exiting this loop or locate the start of
           the next instruction.  */
        ops->translate_insn(db, cpu);
        // tcg_dump_ops(tcg_ctx, false, "insn translate");

        /* Stop translation if translate_insn so indicated.  */
        if (db->is_jmp != DISAS_NEXT) {
            break;
        }

        /* Stop translation if the output buffer is full,
           or we have executed all of the allowed instructions.  */
        if (tcg_op_buf_full(tcg_ctx) || db->num_insns >= db->max_insns) {
            db->is_jmp = DISAS_TOO_MANY;
            break;
        }
#ifdef TARGET_PROTECTS_SUBPAGES
        /* A page that is protected in parts may forbid the code from here on.
         * That is a fault of the next instruction, once these have run. */
        if (in_parts && !uc_code_goes_on(cpu->env_ptr, db->pc_next)) {
            db->is_jmp = DISAS_TOO_MANY;
            break;
        }
#endif
    }

_end_loop:
    /* Emit code to exit the TB, as indicated by db->is_jmp.  */
    ops->tb_stop(db, cpu);
    gen_tb_end(tcg_ctx, db->tb, db->num_insns - bp_insn);
    // tcg_dump_ops(tcg_ctx, false, "tb end");

    /* The disas_log hook may use these values rather than recompute.  */
    db->tb->size = db->pc_next - db->pc_first;
    db->tb->icount = db->num_insns;

    if (block_hook) {
        TCGOp *tcg_op;

        // Unicorn: patch the callback to have the proper block size.
        if (prev_op) {
            // As explained further up in the function where prev_op is
            // assigned, we move forward in the tail queue, so we're modifying the
            // move instruction generated by gen_uc_tracecode() that contains
            // the instruction size to assign the proper size (replacing 0xF1F1F1F1).
            tcg_op = QTAILQ_NEXT(prev_op, link);
        } else {
            // this basic block is the first emulated code ever,
            // so the basic block operand is the first operand
            tcg_op = QTAILQ_FIRST(&tcg_ctx->ops);
        }

        tcg_op->args[1] = db->tb->size;
    }
    if (unlikely(icount_hook)) {
        patch_block_icount(tcg_ctx, prev_icount_op, db->tb);
    }
#ifdef UC_X86_BAKED_EXIT_CHECK
    {
        /* the address for the call, then the call */
        TCGOp *first = baked_prev ? QTAILQ_NEXT(baked_prev, link)
                                  : QTAILQ_FIRST(&tcg_ctx->ops);

        if (tb_cflags(db->tb) & CF_UC_EXIT) {
            /* The halt is the last thing in the block. */
            TCGOp *exit = first;

            tcg_debug_assert(exit->opc == INDEX_op_movi_i64 &&
                             QTAILQ_NEXT(exit, link) == baked_last);
            exit->args[1] = db->pc_next;
        } else {
            TCGOp *op, *next;

            for (op = first;; op = next) {
                next = QTAILQ_NEXT(op, link);
                tcg_op_remove(tcg_ctx, op);
                if (op == baked_last) {
                    break;
                }
            }
        }
    }
#endif

    /* The hooks are told of what the instructions take. */
    if (unlikely(db->code_end > db->pc_next)) {
        db->tb->size = db->code_end - db->pc_first;
    }
}
