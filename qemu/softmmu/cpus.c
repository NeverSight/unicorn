/*
 * QEMU System Emulator
 *
 * Copyright (c) 2003-2008 Fabrice Bellard
 * Modified by NeverD contributors, 2026-12-19: invalidate exit-dependent TBs.
 * Modified by NeverD contributors, 2026-12-23: keep a run's exit blocks on
 * every target.
 * Modified by NeverD contributors, 2026-12-24: keep the blocks of the exits
 * uc_ctl sets.
 * Modified by NeverD contributors, 2026-12-25: a run in a callback notes
 * where the blocks of the runs around it end.
 * Modified by NeverD contributors, 2026-12-26: what a run that has ended
 * leaves for a stop from another thread.
 * Modified by NeverD contributors, 2026-12-29: the blocks that wait while
 * another run goes on.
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
 *
 * Modified by NeverD contributors on 2026-09-30: retain a stop requested by
 * the deadline timer before entering the guest CPU execution loop.
 */

#include "sysemu/tcg.h"
#include "sysemu/cpus.h"
#include "qemu/bitmap.h"
#include "tcg/tcg.h"
#include "exec/tb-hash.h"
#include "accel/tcg/translate-all.h"

#include "uc_priv.h"
#ifdef TARGET_I386
#include "target/i386/unicorn.h"
#include "target/i386/scalar.h"
#endif


int64_t cpu_icount_to_ns(int64_t icount)
{
    // return icount << atomic_read(&timers_state.icount_time_shift);
    // from configure_icount(QemuOpts *opts, Error **errp)
    /* 125MIPS seems a reasonable initial guess at the guest speed.
       It will be corrected fairly quickly anyway.  */
    // timers_state.icount_time_shift = 3;

    return icount << 3;
}

bool cpu_is_stopped(CPUState *cpu)
{
    return cpu->stopped;
}

/* return the time elapsed in VM between vm_start and vm_stop.  Unless
 * icount is active, cpu_get_ticks() uses units of the host CPU cycle
 * counter.
 */
int64_t cpu_get_ticks(void)
{
    return cpu_get_host_ticks();
}

/* Return the monotonic time elapsed in VM, i.e.,
 * the time between vm_start and vm_stop
 */
int64_t cpu_get_clock(void)
{
    return get_clock();
}

static bool cpu_can_run(CPUState *cpu)
{
    if (cpu->stop) {
        return false;
    }
    if (cpu_is_stopped(cpu)) {
        return false;
    }
    return true;
}

static void cpu_handle_guest_debug(CPUState *cpu)
{
    cpu->stopped = true;
}

/* tcg_cpu_exec, resume_all_vcpus and x86_observed_run run once per
 * observed run; keep their layout fixed against unrelated edits. */
static QEMU_ALIGNED(64) int tcg_cpu_exec(struct uc_struct *uc)
{
    int r;
    bool finish = false;

    while (!uc->exit_request) {
        // vm_start may have reset cpu->exit_request after the timer stopped us.
        // The engine stop remains authoritative before any guest instruction.
        if (uc->stop_request) {
            finish = true;
            break;
        }
        CPUState *cpu = uc->cpu;

        //qemu_clock_enable(QEMU_CLOCK_VIRTUAL,
        //                  (cpu->singlestep_enabled & SSTEP_NOTIMER) == 0);
        if (cpu_can_run(cpu)) {
            uc->quit_request = false;
            /* The next block is looked up, which fetches its code. What the
             * hooks of that fetch have allowed runs, whatever they took. */
            uc->fetch_request = false;
            uc->size_recur_mem = 0;
            r = cpu_exec(uc, cpu);

            // quit current TB but continue emulating?
            if (uc->quit_request && !uc->stop_request) {
                /* No block is running, and the CPU has the PC that the
                 * callback wrote. Where the callback had not run inside a
                 * block, or the block ended behind it, this stayed set, and
                 * kept the PC from the later callbacks of the run. */
                uc->skip_sync_pc_on_exit = false;

                // resume cpu
                cpu->halted = 0;
                cpu->exit_request = 0;
                cpu->exception_index = -1;
                cpu_resume(cpu);
            } else if (uc->stop_request) {
                //printf(">>> got STOP request!!!\n");
                finish = true;
                break;
            }

            // save invalid memory access error & quit
            if (uc->invalid_error) {
                // printf(">>> invalid memory accessed, STOP = %u!!!\n", env->invalid_error);
                finish = true;
                break;
            }

            // printf(">>> stop with r = %x, HLT=%x\n", r, EXCP_HLT);
            if (r == EXCP_DEBUG) {
                cpu_handle_guest_debug(cpu);
                break;
            }
            if (r == EXCP_HLT) {
                //printf(">>> got HLT!!!\n");
                finish = true;
                break;
            }
        } else if (cpu->stop || cpu->stopped) {
            // printf(">>> got stopped!!!\n");
            break;
        }
    }
    uc->exit_request = 0;
    uc->cpu->exit_request = 0;
    if (uc->cpu->icount_decr_ptr->u16.high) {
        uc->cpu->icount_decr_ptr->u16.high = 0;
        /* A stop of the next run raises the flag behind this. */
        smp_wmb();
    }
    uc->cpu->tcg_exit_req = 0;

    return finish;
}

void cpu_resume(CPUState *cpu)
{
    cpu->stop = false;
    cpu->stopped = false;
}

static void qemu_tcg_init_vcpu(CPUState *cpu)
{
    /*
     * Initialize TCG regions--once. Now is a good time, because:
     * (1) TCG's init context, prologue and target globals have been set up.
     * (2) qemu_tcg_mttcg_enabled() works now (TCG init code runs before the
     *     -accel flag is processed, so the check doesn't work then).
     */
    if (cpu->uc->tcg_ctx->code_gen_prologue) {
        tcg_region_init(cpu->uc->tcg_ctx);
    }

    cpu->created = true;
}

void qemu_init_vcpu(CPUState *cpu)
{
    cpu->nr_cores = 1;
    cpu->nr_threads = 1;
    cpu->stopped = true;

    qemu_tcg_init_vcpu(cpu);

    return;
}

void cpu_stop_current(struct uc_struct *uc)
{
    if (uc->cpu) {
        uc->cpu->stop = false;
        uc->cpu->stopped = true;
        cpu_exit(uc->cpu);
    }
}



static inline gboolean uc_exit_invalidate_iter(gpointer key, gpointer val, gpointer data) 
{
    uint64_t exit = *((uint64_t*)key);
    uc_engine *uc = (uc_engine*)data;
    
    // Unicorn: Why addr - 1?
    // 
    // 0: INC ecx
    // 1: DEC edx <--- We put exit here, then the range of TB is [0, 1)
    //
    // While tb_invalidate_phys_range invalides [start, end)
    //
    // This function is designed to used with g_tree_foreach
    uc->invalidate_exit(uc, exit);

    return false;
}

static QEMU_NOINLINE void uc_invalidate_exit_tbs_cached(struct uc_struct *uc)
{
    /* A scalar-only run may never create a TB. There is then no cached
     * block crossing the exit and no reason to probe its guest page. */
    if (!tcg_nb_tbs(uc->tcg_ctx)) {
        return;
    }
    if (uc->use_exits) {
        g_tree_foreach(uc->ctl_exits, uc_exit_invalidate_iter, (void *)uc);
    } else {
        int active_levels = uc->nested_level;

        /* A nested run can populate the cache with a TB that crosses an
         * outer run's exit.  Invalidate every still-active exit before the
         * outer run resumes, not only the innermost one. */
        for (int level = 0; level < active_levels; level++) {
            uc_exit_invalidate_iter((gpointer)&uc->exits[level], NULL,
                                    (gpointer)uc);
        }
    }
}

/* Runs on either side of each start. Keep the common no-op inline. */
static inline void uc_invalidate_exit_tbs(struct uc_struct *uc, bool after)
{
    const bool top = !uc->use_exits && uc->nested_level == 1;

    /* A top-level run keeps the blocks it translated for its exit; one
     * with the same exit uses them, any other drops them first. Every
     * target ends a block at an exit with a halt of that exit, so a block
     * translated for it ends there or never reaches it. */
    if (uc->exit_kept && !after) {
        if (top && uc->exits[0] == uc->kept_exit) {
            return;
        }
        uc_drop_kept_exit(uc);
    }
    if (top) {
#ifdef TARGET_I386
        /* No block reaches an exit past every translated byte: there is
         * then nothing to keep or to invalidate. */
        if (uc->exits[0] > uc->tcg_ctx->x86_last_code_byte) {
            return;
        }
#endif
        if (after) {
            uc->kept_exit = uc->exits[0];
            uc->exit_kept = true;
            return;
        }
    }
    if (uc->use_exits) {
        /* The exits uc_ctl sets apply to every run until uc_ctl changes
         * them, which drops these blocks. The first top-level run has
         * cleared the cache of blocks that cross them; from its end on the
         * cache holds nothing that another run with them could not use. */
        if (uc->ctl_exits_kept) {
            return;
        }
        if (after && uc->nested_level == 1) {
            uc->ctl_exits_kept = true;
            return;
        }
    }
    uc_invalidate_exit_tbs_cached(uc);
}

#ifdef TARGET_I386
/* Keep the exception target out of the register and branch path: a
 * function that calls sigsetjmp also pays for it around every call. */
QEMU_NOINLINE bool x86_observed_memory_step(uc_engine *uc,
                                            const X86ObservedStep *step,
                                            uint64_t pc, uint64_t until)
{
    if (!sigsetjmp(uc->jmp_bufs[0], 0)) {
#if defined(_WIN64) && defined(_MSC_VER)
        /* MSVC sees the Win64 setjmp wrapper as an ordinary call. Keep
         * this frame live across a callback or fault: a tail jump would
         * discard the frame that longjmp must return to. */
        volatile bool done = x86_take_observed_step(uc, step, pc, until);
        return done;
#else
        return x86_take_observed_step(uc, step, pc, until);
#endif
    }
    uc->interpreting = false;
    return false;
}

void x86_observed_resume(uc_engine *uc)
{
    /* This run reaches translated code without resume_all_vcpus, so it
     * drops the blocks kept for another exit first, as that would. */
    if (uc->exit_kept && (uc->use_exits || uc->exits[0] != uc->kept_exit)) {
        uc_drop_kept_exit(uc);
    }
    uc->size_recur_mem = 0;
    while (!tcg_cpu_exec(uc)) {
    }
}
#endif

QEMU_ALIGNED(64) void resume_all_vcpus(struct uc_struct* uc)
{
    CPUState *cpu = uc->cpu;

    /* Exit addresses are not part of a TB's cache key. Invalidate a TB that
     * may have crossed a newly selected exit before looking it up. */
    uc_invalidate_exit_tbs(uc, false);

    cpu->halted = 0;
    cpu->exit_request = 0;
    cpu->exception_index = -1;
    cpu_resume(cpu);
    /* static void qemu_tcg_cpu_loop(struct uc_struct *uc) */
    cpu->created = true;
    while (true) {
        if (tcg_cpu_exec(uc)) {
            break;
        }
    }

    // clear the cache of the exits address, since the generated code
    // at that address is to exit emulation, but not for the instruction there.
    // if we dont do this, next time we cannot emulate at that address
    uc_invalidate_exit_tbs(uc, true);

    cpu->created = false;
}

void uc_publish_run(struct uc_struct *uc)
{
    if (uc->cpu) {
        cpu_publish_run(uc->cpu);
    }
}

/* A run that a callback started. */
static QEMU_NOINLINE void vm_start_nested(struct uc_struct *uc)
{
    void *const outer = uc->nested_code;
    TCGContext *const translation = tcg_suspend(uc->tcg_ctx);
    const int32_t exception_index = uc->cpu->exception_index;

    /* The time of a run around it can be up since the flag was reset. */
    if (uc->timed_out) {
        uc->stop_request = true;
    }
    uc->nested_code = uc->tcg_ctx->code_gen_ptr;
    resume_all_vcpus(uc);
    uc->nested_code = outer;
    tcg_resume(uc->tcg_ctx, translation);
    uc->tcg_ctx->dropped_go = uc->tcg_ctx->dropped != NULL;
    /* What ended this run, a halt or an exception, does not end the one
     * around it, whose own exception a callback may be called for. */
    uc->cpu->halted = 0;
    uc->cpu->exception_index = exception_index;
}

void vm_start(struct uc_struct* uc)
{
    if (unlikely(uc->nested_level > 1)) {
        vm_start_nested(uc);
        return;
    }
    resume_all_vcpus(uc);
}

#ifdef TARGET_I386
/* start_vm without its generic setup: the caller has set the exit and
 * the run flags. In 32-bit and 64-bit modes the PC is EIP or RIP. */
QEMU_ALIGNED(64) void x86_observed_run(uc_engine *uc, uint64_t pc)
{
    ((CPUX86State *)uc->cpu->env_ptr)->eip = pc;
    resume_all_vcpus(uc);
}
#endif
