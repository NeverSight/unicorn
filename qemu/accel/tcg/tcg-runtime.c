/* Modified by NeverD contributors, 2026-12-29: exit at the instruction
 * boundary after guest stores or callbacks that change code. */
/*
 * Tiny Code Generator for QEMU
 *
 * Copyright (c) 2008 Fabrice Bellard
 * Modified by NeverD contributors, 2026-12-19: counted x86 execution.
 * Modified by NeverD contributors, 2026-12-24: a callback's new PC in a delay
 * slot or an IT block; the exits out of line; the question an x86 block with
 * a run's end in it asks at each entry.
 * Modified by NeverD contributors, 2026-10-04: bounded successor lookup.
 * Modified by NeverD contributors, 2026-12-25: uc_ask answers what translated
 * code asks; the code hooks of a delay slot.
 * Modified by NeverD contributors, 2026-12-26: a counted run ends in front of
 * the next block; an exit flag without a reason is not followed.
 * Modified by NeverD contributors, 2026-12-28: the next block is looked up
 * without a stack frame; EIP of an x86 block.
 * Modified by NeverD contributors, 2026-12-29: request links for indirect
 * branches on x86.
 * Modified by NeverD contributors, 2027-01-01: keep generic indirect exits
 * read-only while running generated code; preserve the caller of stop checks.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "cpu.h"
#include "exec/helper-proto.h"
#include "exec/cpu_ldst.h"
#include "exec/exec-all.h"
#include "exec/tb-lookup.h"
#include "tcg/tcg.h"
#ifdef TARGET_I386
#include "translate-all.h"
#endif
#include "exec/uc_live_state.h"

#include <uc_priv.h>
#include "uc_trace.h"

/* 32-bit helpers */

int32_t HELPER(div_i32)(int32_t arg1, int32_t arg2)
{
    return arg1 / arg2;
}

int32_t HELPER(rem_i32)(int32_t arg1, int32_t arg2)
{
    return arg1 % arg2;
}

uint32_t HELPER(divu_i32)(uint32_t arg1, uint32_t arg2)
{
    return arg1 / arg2;
}

uint32_t HELPER(remu_i32)(uint32_t arg1, uint32_t arg2)
{
    return arg1 % arg2;
}

/* 64-bit helpers */

uint64_t HELPER(shl_i64)(uint64_t arg1, uint64_t arg2)
{
    return arg1 << arg2;
}

uint64_t HELPER(shr_i64)(uint64_t arg1, uint64_t arg2)
{
    return arg1 >> arg2;
}

int64_t HELPER(sar_i64)(int64_t arg1, int64_t arg2)
{
    return arg1 >> arg2;
}

int64_t HELPER(div_i64)(int64_t arg1, int64_t arg2)
{
    return arg1 / arg2;
}

int64_t HELPER(rem_i64)(int64_t arg1, int64_t arg2)
{
    return arg1 % arg2;
}

uint64_t HELPER(divu_i64)(uint64_t arg1, uint64_t arg2)
{
    return arg1 / arg2;
}

uint64_t HELPER(remu_i64)(uint64_t arg1, uint64_t arg2)
{
    return arg1 % arg2;
}

uint64_t HELPER(muluh_i64)(uint64_t arg1, uint64_t arg2)
{
    uint64_t l, h;
    mulu64(&l, &h, arg1, arg2);
    return h;
}

int64_t HELPER(mulsh_i64)(int64_t arg1, int64_t arg2)
{
    uint64_t l, h;
    muls64(&l, &h, arg1, arg2);
    return h;
}

uint32_t HELPER(clz_i32)(uint32_t arg, uint32_t zero_val)
{
    return arg ? clz32(arg) : zero_val;
}

uint32_t HELPER(ctz_i32)(uint32_t arg, uint32_t zero_val)
{
    return arg ? ctz32(arg) : zero_val;
}

uint64_t HELPER(clz_i64)(uint64_t arg, uint64_t zero_val)
{
    return arg ? clz64(arg) : zero_val;
}

uint64_t HELPER(ctz_i64)(uint64_t arg, uint64_t zero_val)
{
    return arg ? ctz64(arg) : zero_val;
}

uint32_t HELPER(clrsb_i32)(uint32_t arg)
{
    return clrsb32(arg);
}

uint64_t HELPER(clrsb_i64)(uint64_t arg)
{
    return clrsb64(arg);
}

uint32_t HELPER(ctpop_i32)(uint32_t arg)
{
    return ctpop32(arg);
}

uint64_t HELPER(ctpop_i64)(uint64_t arg)
{
    return ctpop64(arg);
}

/* For the end of a run, and for a block that the jump cache does not have. */
static QEMU_NOINLINE void *lookup_tb_ptr(CPUArchState *env)
{
    CPUState *cpu = env_cpu(env);
    TranslationBlock *tb;
    target_ulong cs_base, pc;
    uint32_t flags;
    struct uc_struct *uc = (struct uc_struct *)cpu->uc;

    /* An indirect exit can walk the successor's page tables before returning
     * to cpu_exec. Retire a counted run that is complete before this
     * speculative translation can raise a guest instruction abort. */
    if (uc_count_ends(env)) {
        return uc->tcg_ctx->code_gen_epilogue;
    }

    uint32_t cflags = curr_cflags() | uc_count_cflags(uc);
    tb = tb_lookup__cpu_state(cpu, &pc, &cs_base, &flags, cflags);
    if (tb == NULL) {
        return uc->tcg_ctx->code_gen_epilogue;
    }
    return tb->tc.ptr;
}

/* Loops over many blocks spend much of their time here: with nothing but
 * what nearly every jump needs, so that it takes no stack frame. */
static inline QEMU_ALWAYS_INLINE void *lookup_next_block(CPUArchState *env)
{
    uint32_t cflags = curr_cflags() | CF_UC_CLUSTER;
    TranslationBlock *tb;
    target_ulong cs_base, pc;
    uint32_t flags;

    if (unlikely(env->uc->emu_count)) {
        if (uc_count_ends(env)) {
            return lookup_tb_ptr(env);
        }
        cflags |= uc_count_cflags(env->uc);
    }
    cpu_get_tb_cpu_state(env, &pc, &cs_base, &flags);
    tb = tb_jmp_cache_get(env_cpu(env), tb_jmp_cache_hash_func(env->uc, pc), pc,
                          cs_base, flags, cflags);
    if (unlikely(!tb)) {
        return lookup_tb_ptr(env);
    }
    return tb->tc.ptr;
}

/* At the start of a cache line, wherever the code in front of it ends. */
QEMU_ALIGNED(64) void *HELPER(lookup_tb_ptr)(CPUArchState *env)
{
    return lookup_next_block(env);
}

#ifdef TARGET_I386
/* The branch at the end of the block SOURCE goes elsewhere than last time.
 * As long as it has no link it leaves by exit zero, which asks for one. */
QEMU_ALIGNED(64) void *HELPER(x86_lookup_or_link)(CPUArchState *env,
                                                  void *source)
{
    TranslationBlock *tb = source;

    if (unlikely(!tb->jmp_dest[0])) {
#if TCG_TARGET_HAS_x86_br_same
        /* The x86-64 register prefix shares a reset path that reloads EIP
         * from this word. Other backends already have EIP and must leave the
         * TB in executable memory alone until tb_add_jump installs a link. */
        tb->x86_linked_pc = env->eip;
#endif
        return (char *)tb->tc.ptr + tb->jmp_reset_offset[0];
    }
    return lookup_next_block(env);
}
#endif

void HELPER(exit_atomic)(CPUArchState *env)
{
    cpu_loop_exit_atomic(env_cpu(env), GETPC());
}

#ifdef UC_HAS_LAZY_FLAGS
bool uc_lazy_flags_changed(CPUArchState *env, const UCLazyFlags *flags)
{
    UCLazyFlags written;
    uint64_t value;

    uc_lazy_flags_save(env, &written);
    value = uc_lazy_flags_value(env);
    UC_LAZY_FLAGS(UC_LAZY_FLAGS_LOAD)
    if (uc_lazy_flags_value(env) == value) {
        UC_LAZY_FLAGS(UC_LAZY_FLAGS_LOAD)
        return false;
    }
    flags = &written;
    UC_LAZY_FLAGS(UC_LAZY_FLAGS_LOAD)
    return true;
}
#endif

/* Whether a callback has written the PC. A block that is entered then is not
 * where the run goes on: the callback mapped its page, when the block was
 * looked up. */
static inline bool new_pc_waits(uc_engine *uc)
{
    return uc->skip_sync_pc_on_exit && cpu_loop_exit_requested(uc->cpu);
}

/* The exits, out of line: the checks run at every block start and after
 * every callback, and keep no stack frame this way. */
static QEMU_NOINLINE void leave_run(uc_engine *uc, target_ulong pc,
                                    bool check_exit_address,
                                    uint32_t in_delay_slot, uintptr_t retaddr)
{
    uc_callback_returns(uc);
    if (check_exit_address && !new_pc_waits(uc) && uc_addr_is_exit(uc, pc)) {
        TranslationBlock *tb = tcg_tb_lookup(uc->tcg_ctx, retaddr);

        tcg_debug_assert(tb && tb->pc == pc);
        cpu_begin_at_tb(uc->cpu, tb);
        uc->cpu->halted = 1;
        uc->cpu->exception_index = EXCP_HLT;
        cpu_loop_exit(uc->cpu);
    }

#ifdef TARGET_SPARC
    /* Behind a branch that is not taken the PC says how to go on: nothing of
     * the instruction in its delay slot needs to run, or to be reported. */
    if (in_delay_slot == UC_ASK_SLOT &&
        (uc->stop_request || uc->fetch_request) && !uc->skip_sync_pc_on_exit) {
        cpu_restore_state(uc->cpu, retaddr, true);
        in_delay_slot = uc_mid_sequence(uc->cpu->env_ptr);
    }
#endif
    /* A block that exits for a code change will fetch the next instruction
     * at dispatch. A fetch here would consume its exit request. */
    if (uc_fetch_waits(uc) && !in_delay_slot && !uc->quit_request) {
        uc_fetch_again(uc, retaddr,
                       check_exit_address ? UC_FETCH_BLOCK : UC_FETCH_INSN);
        if (uc_fetch_waits(uc)) {
            /* The hooks of the fetch have asked for that of the next
             * instruction. */
            return;
        }
    }
#ifdef TARGET_I386
    if (uc_smc_waits(uc) && retaddr < uc->smc_end) {
        /* A store or its callback changed code. The instruction still
         * has work to do before advancing the PC. */
        return;
    }
#endif
    /* A stop waits out a delay slot, but a callback's new PC, with the
     * state the callback set, takes effect at once. */
    if (cpu_loop_exit_requested(uc->cpu) &&
        (!in_delay_slot || uc->skip_sync_pc_on_exit) &&
        !cpu_exit_flag_is_late(uc->cpu)) {
        if (uc->nested_level == 1) {
            /* Only the outermost run owns the executable buffer. */
            tb_exec_unlock(uc);
        }
        uc->cpu->tcg_exit_req = 0;

        if (uc->skip_sync_pc_on_exit) {
#ifdef TARGET_I386
            /* A block is charged behind the question at its start. */
            if (!check_exit_address && uc->emu_count > 1 && !uc->count_hook) {
                x86_refund_redirect(uc->cpu, retaddr);
            }
#endif
            uc->skip_sync_pc_on_exit = false;
            cpu_loop_exit(uc->cpu);
        } else {
            cpu_loop_exit_restore(uc->cpu, retaddr);
        }
    }
}

#ifdef TARGET_I386
/* A block that reaches the address its run ends at has the halt of that
 * run in it. It stays in the cache when another run ends elsewhere, and
 * is asked here, before anything of it runs and before its hook is told
 * of it, whether its address still ends the run. If it does not, the
 * block is dropped and translated anew as one that goes on. */
static void ask_baked(CPUX86State *env, target_ulong exit, uintptr_t retaddr)
{
    uc_engine *uc = env->uc;

    uc_callback_returns(uc);
    if (unlikely(new_pc_waits(uc))) {
        leave_run(uc, 0, true, UC_ASK_STOP, retaddr);
    }
    if (unlikely(!uc_addr_is_exit(uc, exit))) {
        TranslationBlock *tb = tcg_tb_lookup(uc->tcg_ctx, retaddr);

        /* A linked jump does not write the instruction pointer on its
         * way here: without it the dispatch would run the block that
         * jumped a second time. */
        tcg_debug_assert(tb);
        env->eip = x86_code_offset(tb->pc, tb->cs_base);
        tb_phys_invalidate(uc->tcg_ctx, tb, -1);
        cpu_loop_exit_noexc(uc->cpu);
    }
}

/* These hooks supply a completed instruction, not a before-instruction
 * event. Stop at its successor unless the observer wrote a different PC.
 * The completed instruction keeps its charge in either case. */
static void ask_insn(CPUX86State *env, target_ulong next, uintptr_t retaddr)
{
    uc_engine *uc = env->uc;

    uc_callback_returns(uc);
    if (uc_fetch_waits(uc)) {
        env->eip = next;
        env->eflags &= ~RF_MASK;
        uc_fetch_again(uc, retaddr, UC_FETCH_NEXT);
        if (uc_fetch_waits(uc)) {
            return;
        }
    }
    if (cpu_loop_exit_requested(uc->cpu)) {
        if (!uc->skip_sync_pc_on_exit) {
            env->eip = next;
            env->eflags &= ~RF_MASK;
            uc->skip_sync_pc_on_exit = true;
        }
        leave_run(uc, 0, false, UC_ASK_STOP, retaddr);
    }
}
#endif

/* The full answer to a question of translated code, which leaves the block or
 * returns. RETADDR is the host address the question stands at. */
void uc_ask(CPUArchState *env, target_ulong pc, uint32_t what,
            uintptr_t retaddr)
{
    uc_engine *uc = env->uc;
    const bool entry = what & UC_ASK_ENTRY;

    uc_keep_caller(retaddr);

#ifdef TARGET_I386
    if (what == UC_ASK_BAKED) {
        ask_baked(env, pc, retaddr);
        return;
    }
    if (what == UC_ASK_INSN) {
        ask_insn(env, pc, retaddr);
        return;
    }
#endif
    /*
     * Exit addresses are run-specific while translated blocks are cached.
     * Check at execution time so a block chained during an earlier run cannot
     * bypass a newly selected exit address. A run with several exits looks
     * them up out of line.
     */
    const bool maybe_exit =
        unlikely(entry) &&
        (uc->use_exits ||
         (uc->nested_level && uc->exits[uc->nested_level - 1] == pc));

    if (unlikely(maybe_exit || cpu_loop_exit_requested(uc->cpu))) {
        leave_run(uc, pc, entry, what & ~UC_ASK_ENTRY, retaddr);
    }
}

/* A backend may answer the common case of these inline and call uc_ask for
 * the rest (tcg_out_question of the x86 backend). */
void HELPER(check_entry)(CPUArchState *env, target_ulong pc)
{
    uc_ask(env, pc, UC_ASK_ENTRY, GETPC());
}

/* In front of the question at the start of a block that is reported, where the
 * run counts with a hook: a run that is complete does not enter the block. */
void HELPER(check_count)(CPUArchState *env)
{
    if (uc_count_reached(env->uc)) {
        uc_emu_stop(env->uc);
    }
}

/* The start of a block in a delay slot. */
void HELPER(check_slot_entry)(CPUArchState *env, target_ulong pc)
{
    uc_ask(env, pc, UC_ASK_ENTRY | UC_ASK_NEW_PC, GETPC());
}

/* Behind the callbacks that were told of a block. The run does not end
 * there: that was asked in front of them. They can have stopped the run or
 * have changed its list of exits. */
void HELPER(check_reported)(CPUArchState *env, target_ulong pc)
{
    uc_ask(env, pc, UC_ASK_ENTRY, GETPC());
}

void HELPER(check_stop)(CPUArchState *env)
{
    uc_ask(env, 0, UC_ASK_STOP, GETPC());
}

void HELPER(check_slot)(CPUArchState *env)
{
    uc_ask(env, 0, UC_ASK_SLOT, GETPC());
}

/* The code hooks of an instruction in a delay slot. It is executed although
 * a stop waits, except behind a branch that is not taken, which only the
 * state in front of the instruction tells: see leave_run. */
void HELPER(uc_traceslot)(CPUArchState *env, uint32_t size, uint32_t index,
                          uint64_t pc)
{
    if (uc_mid_sequence(env)) {
        index |= UC_HOOK_FLAG_STOP_WAITS;
    }
    uc_dispatch_trace(env->uc, index, pc, size, GETPC());
}

/* Where a stop has to wait, but not a new PC: behind the write of an
 * instruction that has read what it wrote, and behind an iteration of INS
 * or OUTS, before the jump to the next one writes over the PC. */
void HELPER(check_new_pc)(CPUArchState *env)
{
    uc_ask(env, 0, UC_ASK_NEW_PC, GETPC());
}

#ifdef TARGET_I386
/* Behind a code hook that raised the exit flag: whether to leave the block.
 * It stays if the hook has only started a run of its own. */
uint32_t HELPER(x86_leave_trace)(CPUArchState *env)
{
    uc_engine *uc = env->uc;

    uc_callback_returns(uc);
    if (likely(uc->stop_request)) {
        uc->skip_sync_pc_on_exit = false;
        return true;
    }
    if (uc_fetch_waits(uc)) {
        uc_fetch_again(uc, GETPC(), UC_FETCH_INSN);
    }
    if (!cpu_loop_exit_requested(uc->cpu) || uc_fetch_waits(uc) ||
        uc_smc_waits(uc) || cpu_exit_flag_is_late(uc->cpu)) {
        return false;
    }
    uc->skip_sync_pc_on_exit = false;
    return true;
}

void HELPER(x86_check_insn)(CPUX86State *env, target_ulong next)
{
    uc_ask(env, next, UC_ASK_INSN, GETPC());
}

void HELPER(x86_check_baked_exit)(CPUX86State *env, target_ulong exit)
{
    uc_ask(env, exit, UC_ASK_BAKED, GETPC());
}
#endif
