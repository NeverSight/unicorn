/*
 *  emulator main execution loop
 *
 *  Copyright (c) 2003-2005 Fabrice Bellard
 *  Modified by NeverD contributors, 2026-12-22: counts, generated code entry,
 *  m68k RTE and M-profile exception return.
 *  Modified by NeverD contributors, 2026-12-23: the PC after exceptions that
 *  are not system calls.
 *  Modified by NeverD contributors, 2026-10-04: count-one execution boundaries.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 *  Modified by NeverD contributors, 2026-12-24: exception callbacks end the
 *  record of a run they started; a run clears the jump cache it finds raw.
 *  Modified by NeverD contributors, 2026-12-25: a block that a flush kept is
 *  compared with memory when it is looked up; a stop waits in a delay slot;
 *  the PC behind the system calls of every target.
 *  Modified by NeverD contributors, 2026-12-26: a run ends before the next
 *  block is looked up; m68k RTE is no longer finished here; the exit flag
 *  and a stop from another thread; making a block; leaving at a run's end.
 *  Modified by NeverD contributors, 2026-12-27: MSVC links blocks like others;
 *  a run in modes of the host's floating-point unit of its own.
 *  Modified by NeverD contributors, 2026-12-28: x86 code ends at the limit of
 *  its segment.
 *  Modified by NeverD contributors, 2026-12-29: the block that a new edge
 *  comes from; blocks that were dropped while they ran; indirect branches ask
 *  for links only so often; exits from the middle of a block, and which part
 *  of it was left.
 */

#include "qemu/osdep.h"
#include "qemu-common.h"
#include "hw/core/cpu.h"
#include "exec/exec-all.h"
#include "tcg/tcg.h"
#include "qemu/atomic.h"
#include "qemu/timer.h"
#include "exec/tb-hash.h"
#include "exec/tb-lookup.h"
#include "sysemu/cpus.h"
#include "exec/uc_live_state.h"
#include "fpu/host-modes.h"
#include "uc_priv.h"

/* -icount align implementation. */

typedef struct SyncClocks {
    int64_t diff_clk;
    int64_t last_cpu_icount;
    int64_t realtime_clock;
} SyncClocks;

/* Allow the guest to have a max 3ms advance.
 * The difference between the 2 clocks could therefore
 * oscillate around 0.
 */
#define VM_CLOCK_ADVANCE 3000000
#define THRESHOLD_REDUCE 1.5
#define MAX_DELAY_PRINT_RATE 2000000000LL
#define MAX_NB_PRINTS 100

/* The JIT entry is generated at the beginning of a code mapping. Clang's
 * function-type sanitizer expects a compiler-supplied type word immediately
 * before each callee. Only the generated entry lacks this metadata. */
#if defined(__clang__) && !defined(HAVE_TCG_QEMU_TB_EXEC)
__attribute__((no_sanitize("function")))
#endif
static inline uintptr_t enter_generated_code(CPUArchState *env, uint8_t *code)
{
    return tcg_qemu_tb_exec(env, code);
}

/* Execute a TB, and fix up the CPU state afterwards if necessary */
static inline tcg_target_ulong cpu_tb_exec(CPUState *cpu, TranslationBlock *itb)
{
    CPUArchState *env = cpu->env_ptr;
    uintptr_t ret;
    TranslationBlock *last_tb;
    int tb_exit;
    uint8_t *tb_ptr = itb->tc.ptr;

    UC_TRACE_START(UC_TRACE_TB_EXEC);
    tb_exec_lock(cpu->uc);
    ret = enter_generated_code(env, tb_ptr);
    if (cpu->uc->nested_level == 1) {
        // Only unlock (allow writing to JIT area) if we are the outmost uc_emu_start
        tb_exec_unlock(cpu->uc);
    }
    UC_TRACE_END(UC_TRACE_TB_EXEC, "[uc] exec tb 0x%" PRIx64 ": ", itb->pc);

    cpu->can_do_io = 1;
    last_tb = (TranslationBlock *)(ret & ~TB_EXIT_MASK);
    tb_exit = ret & TB_EXIT_MASK;
    // trace_exec_tb_exit(last_tb, tb_exit);

    if (tb_exit == TB_EXIT_REQUESTED) {
        /* We didn't start executing this TB (eg because the instruction
         * counter hit zero); we must restore the guest PC to the address
         * of the start of the TB.
         */
        if (!HOOK_EXISTS(env->uc, UC_HOOK_CODE)) {
            // We should sync pc for R/W error.
            switch (env->uc->invalid_error) {
                case UC_ERR_WRITE_PROT:
                case UC_ERR_READ_PROT:
                case UC_ERR_FETCH_PROT:
                case UC_ERR_WRITE_UNMAPPED:
                case UC_ERR_READ_UNMAPPED:
                case UC_ERR_FETCH_UNMAPPED:
                case UC_ERR_WRITE_UNALIGNED:
                case UC_ERR_READ_UNALIGNED:
                case UC_ERR_FETCH_UNALIGNED:
                    break;
                default:
                    // If we receive a quit request, users has sync-ed PC themselves.
                    if (!cpu->uc->quit_request) {
                        cpu_begin_at_tb(cpu, last_tb);
                    }
            }
        }

        cpu->tcg_exit_req = 0;
    }
    return ret;
}

struct tb_desc {
    target_ulong pc;
    target_ulong cs_base;
    CPUArchState *env;
    tb_page_addr_t phys_page1;
    uint32_t flags;
    uint32_t cf_mask;
    uint32_t trace_vcpu_dstate;
};

static bool tb_lookup_cmp(struct uc_struct *uc, const void *p, const void *d)
{
    const TranslationBlock *tb = p;
    const struct tb_desc *desc = d;

    if (tb->pc == desc->pc &&
        tb->page_addr[0] == desc->phys_page1 &&
        tb->cs_base == desc->cs_base &&
        tb->flags == desc->flags &&
        tb->trace_vcpu_dstate == desc->trace_vcpu_dstate &&
        (tb_cflags(tb) & (CF_HASH_MASK | CF_INVALID)) == desc->cf_mask) {
        /* check next page if needed */
        if (tb->page_addr[1] == -1) {
            return true;
        } else {
            tb_page_addr_t phys_page2;
            target_ulong virt_page2;

            virt_page2 = tb_next_page(uc, desc->pc, desc->flags);
            phys_page2 = get_page_addr_code(desc->env, virt_page2);
            if (tb->page_addr[1] == phys_page2) {
                return true;
            }
        }
    }
    return false;
}

TranslationBlock *tb_htable_lookup(CPUState *cpu, target_ulong pc,
                                   target_ulong cs_base, uint32_t flags,
                                   uint32_t cf_mask)
{
    struct uc_struct *uc = cpu->uc;
    TranslationBlock *tb;
    tb_page_addr_t phys_pc;
    struct tb_desc desc;
    uint32_t h;

    desc.env = (CPUArchState *)cpu->env_ptr;
    desc.cs_base = cs_base;
    desc.flags = flags;
    desc.cf_mask = cf_mask;
    desc.trace_vcpu_dstate = *cpu->trace_dstate;
    desc.pc = pc;
#ifdef TARGET_I386
    /* Behind the end of its segment there is no code, whatever the memory
     * holds, or whether there is any. This is the way to every block that
     * is not known to the jump cache, or a new one. */
    if (x86_code_ends(pc, cs_base)) {
        raise_exception_err(desc.env, EXCP0D_GPF, 0);
    }
#endif
    phys_pc = get_page_addr_code(desc.env, pc);
    if (phys_pc == -1) {
        return NULL;
    }
    desc.phys_page1 = phys_pc & TARGET_PAGE_MASK;
    h = tb_hash_func(phys_pc, pc, flags, cf_mask, *cpu->trace_dstate);
    tb = qht_lookup_custom(uc, &cpu->uc->tcg_ctx->tb_ctx.htable, &desc, h, tb_lookup_cmp);
    /* Every block is found here first after uc_ctl_flush_tb, which clears
     * the jump cache; the ones it is linked to are looked at with it. */
    if (tb && unlikely(tb->checked_at < uc->tb_flush_epoch) &&
        !tb_check_code(uc, tb)) {
        return NULL;
    }
    return tb;
}

void tb_set_jmp_target(TranslationBlock *tb, int n, uintptr_t addr)
{
    if (TCG_TARGET_HAS_direct_jump) {
        uintptr_t offset =
            n < TB_EXIT_SIDE ? tb->jmp_target_arg[n]
                             : tb->side_exits[n - TB_EXIT_SIDE].jmp_insn_offset;
        uintptr_t tc_ptr = (uintptr_t)tb->tc.ptr;
        tb_target_set_jmp_target(tc_ptr, tc_ptr + offset, addr);
    } else {
        tb->jmp_target_arg[n] = addr;
    }
}

/* The indirect branch at the end of TB has asked for a link that cannot be
 * made. That takes longer than to look the next block up, and with its budget
 * used up the branch does nothing else any more: no target matches then, but
 * the block itself. */
static inline void tb_link_refused(TranslationBlock *tb, int n)
{
#ifdef TARGET_I386
    enum { Price = 8 };

    if (n || !tb->x86_learned_exit) {
        return;
    }
    if (tb->x86_link_budget > Price) {
        tb->x86_link_budget -= Price;
        return;
    }
    tb->x86_link_budget = 0;
    tb->x86_linked_pc = tb->pc;
    atomic_or(&tb->jmp_dest[0], 1);
#endif
}

static inline void tb_add_jump(CPUState *cpu, TranslationBlock *tb, int n,
                               TranslationBlock *tb_next)
{
    uintptr_t old;
#ifdef TARGET_I386
    /* Direct jumps do not leave the pages of the block. */
    const bool learned = !n && tb->x86_learned_exit;
    const bool cross = (learned || (n <= 1 && tb->x86_dispatch_reg)) &&
                       ((tb->pc ^ tb_next->pc) & TARGET_PAGE_MASK);

    /* A block can outlive the address space in which it was translated.
     * Check again at installation. tb_find already excludes a destination
     * that spans pages or implements a short budget tail. */
    if (cross && (tb->page_addr[1] != -1 ||
                  (tb_cflags(tb_next) & (CF_NOCACHE | CF_UC_EXIT)) ||
                  (learned && !tb->x86_link_budget) ||
                  !x86_can_link_pages(cpu))) {
        tb_link_refused(tb, n);
        return;
    }
#endif

    assert(n < TB_EXIT_SIDE + tb->nb_side_exits);

    /* make sure the destination TB is valid */
    if (tb_next->cflags & CF_INVALID) {
        goto out_unlock_next;
    }
    /* Atomically claim the jump destination slot only if it was NULL */
    old = atomic_cmpxchg(tb_jmp_dest(tb, n), (uintptr_t)NULL,
                         (uintptr_t)tb_next);
    if (old) {
        goto out_unlock_next;
    }

#ifdef TARGET_I386
    if (!n && tb->x86_dispatch_reg) {
        /* The predicted instruction is only a hint. Require the actual
         * linked block to contain exactly that register jump. Unlinking
         * this dependency disables exit one, even if its target survives. */
        tb->x86_dispatch_ready = tb_next->icount == 1 &&
            tb_next->x86_register_jump == tb->x86_dispatch_reg &&
            !(tb_cflags(tb_next) & ~CF_CLUSTER_MASK);
    } else if (!n || (n == 1 && tb->x86_dispatch_reg)) {
        tb->x86_linked_pc = tb_next->pc;
    }
    /* Every flush of the TLB takes such a link away. */
    if (learned && cross && !tb->x86_register_jump) {
        tb->x86_link_budget--;
    }
    if (cross && !tb_next->x86_page_target) {
        TCGContext *s = cpu->uc->tcg_ctx;
        tb_next->x86_page_next = s->x86_page_targets;
        tb_next->x86_page_target = true;
        s->x86_page_targets = tb_next;
    }
#endif
    /* patch the native jump address */
    tb_set_jmp_target(tb, n, (uintptr_t)tb_next->tc.ptr);

    /* add in TB jmp list */
    *tb_jmp_list_next(tb, n) = tb_next->jmp_list_head;
    tb_next->jmp_list_head = (uintptr_t)tb | n;

    return;

 out_unlock_next:
    return;
}

/* No block begins at PC yet. Out of line: the records that the hooks of a new
 * edge are given would cost every run a larger frame, and the check of it. */
static QEMU_NOINLINE TranslationBlock *tb_make(CPUState *cpu, target_ulong pc,
                                               target_ulong cs_base,
                                               uint32_t flags, uint32_t cf_mask)
{
    TranslationBlock *tb;
    uc_tb cur_tb, prev_tb;
    uc_engine *uc = cpu->uc;
    const uintptr_t left =
        tcg_tb_from_offset(uc->tcg_ctx, cpu->last_tb_offset);
    struct list_item *cur;
    struct hook *hook;

    /* The new block may get the memory of that one. */
    if (left) {
        tb_part_left(left, &prev_tb);
    }
    mmap_lock();
    tb = tb_gen_code(cpu, pc, cs_base, flags, cf_mask, false);
    mmap_unlock();
#ifdef TARGET_I386
    if (unlikely(!tb)) {
        uc->invalid_error = UC_ERR_NOMEM;
        cpu->exception_index = EXCP_HLT;
        cpu_loop_exit(cpu);
    }
#endif
    /* We add the TB in the virtual pc hash table for the fast lookup */
    cpu_tb_jmp_cache_set(cpu, tb_jmp_cache_hash_func(cpu->uc, pc), tb);

    if (left) {
        UC_TB_COPY(&cur_tb, tb);
        for (cur = uc->hook[UC_HOOK_EDGE_GENERATED_IDX].head;
             cur != NULL && (hook = (struct hook *)cur->data);
             cur = cur->next) {
            if (hook->to_delete) {
                continue;
            }

            if (HOOK_BOUND_CHECK(hook, (uint64_t)tb->pc)) {
                JIT_CALLBACK_GUARD(((uc_hook_edge_gen_t)hook->callback)(
                    uc, &cur_tb, &prev_tb, hook->user_data));
            }
        }
    }
    return tb;
}

/* NULL where the run ends. */
static inline TranslationBlock *tb_find(CPUState *cpu,
                                        TranslationBlock *last_tb,
                                        int tb_exit, uint32_t cf_mask)
{
    TranslationBlock *tb;
    target_ulong cs_base, pc;
    uint32_t flags;

    tb = tb_lookup__cpu_state(cpu, &pc, &cs_base, &flags, cf_mask);
    if (!tb && (cf_mask & CF_UC_COUNT) && !(cf_mask & CF_COUNT_MASK)) {
        size_t left = cpu->uc->emu_count - cpu->uc->emu_counter;
        if (left < TCG_MAX_INSNS) {
            tb = tb_lookup__cpu_state(cpu, &pc, &cs_base, &flags,
                                      cf_mask | (uint32_t)left);
        }
    }
    if (tb == NULL) {
        if (uc_run_ends(cpu->uc, pc)) {
            return NULL;
        }
        tb = tb_make(cpu, pc, cs_base, flags, cf_mask);
    }
    /* We don't take care of direct jumps when address mapping changes in
     * system emulation. So it's not safe to make a direct jump to a TB
     * spanning two pages because the mapping for the second page can change.
     */
    /* Never chain to a budget tail. A future run could enter it with
     * enough allowance for the entire block. */
    if (tb->page_addr[1] != -1 ||
        ((cf_mask & CF_UC_COUNT) && (tb_cflags(tb) & CF_COUNT_MASK))) {
        if (last_tb) {
            tb_link_refused(last_tb, tb_exit);
        }
        last_tb = NULL;
    }
    /* See if we can patch the calling TB. */
    if (last_tb) {
        tb_exec_unlock(cpu->uc);
        tb_add_jump(cpu, last_tb, tb_exit, tb);
        tb_exec_lock(cpu->uc);
    }

    return tb;
}

static inline bool cpu_handle_halt(CPUState *cpu)
{
    if (cpu->halted) {
#if 0
#if defined(TARGET_I386)
        if ((cpu->interrupt_request & CPU_INTERRUPT_POLL)
            && replay_interrupt()) {
            X86CPU *x86_cpu = X86_CPU(cpu);
            apic_poll_irq(x86_cpu->apic_state);
            cpu_reset_interrupt(cpu, CPU_INTERRUPT_POLL);
        }
#endif
#endif
        if (!cpu_has_work(cpu)) {
            return true;
        }

        cpu->halted = 0;
    }

    return false;
}

static inline void cpu_handle_debug_exception(CPUState *cpu)
{
    CPUClass *cc = CPU_GET_CLASS(cpu);
    CPUWatchpoint *wp;

    if (!cpu->watchpoint_hit) {
        QTAILQ_FOREACH(wp, &cpu->watchpoints, entry) {
            wp->flags &= ~BP_WATCHPOINT_HIT;
        }
    }

    cc->debug_excp_handler(cpu);
}

/* A stop waits also where one block ends between a branch and its delay slot,
 * and the next one begins. A new PC does not, nor does the end of a run
 * whose access has failed in the slot. */
static inline bool stop_waits(CPUState *cpu)
{
    uc_engine *uc = cpu->uc;

    return uc->stop_request && !uc->quit_request && !uc->invalid_error &&
           uc_mid_sequence(cpu->env_ptr);
}

/* Behind the hooks of an exception: the instruction has not been executed. No
 * end of a run waits for it in a delay slot, for it may raise the exception
 * each time. The next run goes on there, with the branch pending. */
static inline bool ends_in_slot(CPUState *cpu)
{
    uc_engine *uc = cpu->uc;

    if (!uc_mid_sequence(cpu->env_ptr)) {
        return false;
    }
    if (uc_count_reached(uc)) {
        uc_emu_stop(uc);
    }
    return stop_waits(cpu);
}

static inline bool cpu_handle_exception(CPUState *cpu, int *ret)
{
    bool catched = false;
    struct uc_struct *uc = cpu->uc;
    struct hook *hook;

    /* Avoid invoking the architecture's invalid-instruction classifier
     * at normal entry, when the requested exit has been reached, or for a
     * stop or a new PC. */
    if (likely(cpu->exception_index < 0)) {
        return false;
    }
    if (cpu->exception_index == EXCP_HLT ||
        cpu->exception_index == EXCP_INTERRUPT) {
        *ret = cpu->exception_index;
        cpu->exception_index = -1;
        return true;
    }
#if defined(TARGET_ARM)
    /* QEMU finishes M-profile exception return, a BX to an EXC_RETURN value,
     * in its exception code, which pops the exception frame. A return that
     * fails its checks keeps the exception, with the fault status set, for
     * the hooks. */
    if (cpu->exception_index == EXCP_EXCEPTION_EXIT) {
        CPU_GET_CLASS(cpu)->do_interrupt(cpu);
        if (cpu->exception_index == -1) {
            return false;
        }
    }
#endif

    if (cpu->uc->stop_interrupt && cpu->uc->stop_interrupt(cpu->uc, cpu->exception_index)) {
        // Unicorn: call registered invalid instruction callbacks
        catched = false;
        HOOK_FOREACH_VAR_DECLARE;
        HOOK_FOREACH(uc, hook, UC_HOOK_INSN_INVALID) {
            if (hook->to_delete) {
                continue;
            }
            JIT_CALLBACK_GUARD_VAR(catched, ((uc_cb_hookinsn_invalid_t)hook->callback)(uc, hook->user_data));
            if (catched) {
                break;
            }
        }
        if (!catched) {
            uc->invalid_error = UC_ERR_INSN_INVALID;
            // we want to stop emulation
            *ret = EXCP_HLT;
            return true;
        }
        // Continue execution because user hints us it has been handled
        cpu->exception_index = -1;
        *ret = EXCP_INTERRUPT;
        return ends_in_slot(cpu);
    }

    if (cpu->exception_index >= EXCP_INTERRUPT) {
        /* exit request from the cpu execution loop */
        *ret = cpu->exception_index;
        if (*ret == EXCP_DEBUG) {
            cpu_handle_debug_exception(cpu);
        }
        cpu->exception_index = -1;
        return true;
    } else {
#if defined(TARGET_X86_64)
        CPUArchState *env = cpu->env_ptr;
        if (env->exception_is_int) {
            // point EIP to the next instruction after INT
            env->eip = env->exception_next_eip;
        }
#endif
        /* A system call continues after its instruction, so the hook can
         * emulate it and resume: at the target of the branch if the call is
         * in its delay slot. Any other exception keeps the PC of the
         * instruction that raised it, as QEMU restored it: these targets
         * advanced the PC for every exception, and MIPS set it to the
         * successor of the last system call, or to 0. */
#if defined(TARGET_MIPS) || defined(TARGET_MIPS64)
        CPUMIPSState *env = &(MIPS_CPU(cpu)->env);
        if (cpu->exception_index == EXCP_SYSCALL) {
            cpu_mips_end_syscall(env);
        }
#endif
#if defined(TARGET_RISCV)
        CPURISCVState *env = &(RISCV_CPU(uc->cpu)->env);
        if (cpu->exception_index >= RISCV_EXCP_U_ECALL &&
            cpu->exception_index <= RISCV_EXCP_M_ECALL) {
            env->pc += 4;
        }
#endif
#if defined(TARGET_SPARC)
        CPUSPARCState *env = &(SPARC_CPU(uc->cpu)->env);
        /* Software traps (Ticc) are the system calls. */
        if (cpu->exception_index >= TT_TRAP) {
            env->pc = env->npc;
            env->npc = env->pc + 4;
        }
#endif
#if defined(TARGET_M68K)
        CPUM68KState *env = &(M68K_CPU(uc->cpu)->env);
        if (cpu->exception_index >= EXCP_TRAP0 &&
            cpu->exception_index <= EXCP_TRAP15) {
            env->pc += 2;
        }
#endif
#if defined(TARGET_S390X)
        CPUS390XState *env = &(S390_CPU(uc->cpu)->env);
        if (cpu->exception_index == EXCP_SVC) {
            /* of the EXECUTE, if the SVC is the target of one */
            env->psw.addr += env->int_svc_ilen;
        }
#endif
#if defined(TARGET_PPC)
        CPUPPCState *env = &(POWERPC_CPU(uc->cpu)->env);
        if (cpu->exception_index == POWERPC_EXCP_SYSCALL) {
            env->nip += 4;
        }
#endif
        // Unicorn: call registered interrupt callbacks
        catched = false;
        HOOK_FOREACH_VAR_DECLARE;
        HOOK_FOREACH(uc, hook, UC_HOOK_INTR) {
            if (hook->to_delete) {
                continue;
            }
            /* MIPS has named the error of an access, for a run that no hook
             * deals with the exception of. */
            uc->invalid_error = UC_ERR_OK;
            JIT_CALLBACK_GUARD(((uc_cb_hookintr_t)hook->callback)(uc, cpu->exception_index, hook->user_data));
            catched = true;
        }
        // Unicorn: If un-catched interrupt, stop executions.
        if (!catched) {
            // printf("AAAAAAAAAAAA\n"); qq
            if (uc->invalid_error == UC_ERR_OK) {
                uc->invalid_error = UC_ERR_EXCEPTION;
            }
#if defined(TARGET_X86_64)
            /* The run reports the exception and ends, so it is no longer
             * in flight. Otherwise the next run would escalate its first
             * exception to a double fault, and the one after that to a
             * triple fault, which ends a run without an error. */
            env->old_exception = -1;
#endif
            cpu->halted = 1;
            *ret = EXCP_HLT;
            return true;
        }

        cpu->exception_index = -1;
#if defined(TARGET_X86_64)
        /* NeverD contributors, 2026-09-30: a hook-delivered exception is
         * acknowledged just like native IDT delivery. Do not retain it as
         * an exception in flight when the caller resumes guest execution. */
        env->old_exception = cpu->exception_index;
#endif
    }

    *ret = EXCP_INTERRUPT;
    return ends_in_slot(cpu);
}

static inline bool cpu_handle_interrupt(CPUState *cpu,
                                        TranslationBlock **last_tb)
{
    CPUClass *cc = CPU_GET_CLASS(cpu);

    /* Clear the interrupt flag now since we're processing
     * cpu->interrupt_request and cpu->exit_request.
     * Where it is down nothing is stored, which could take back what another
     * thread asks for at this moment. A stop leaves it up, for the end of the
     * run to put down. That thread's cpu->exit_request may be lost, as a run
     * resets it when it begins: the stop itself counts.
     */
    if (cpu_neg(cpu)->icount_decr.u16.high &&
        (cpu->uc->stop_request || cpu_take_exit_flag(cpu))) {
        cpu->exit_request = 1;
    }

    if (unlikely(cpu->interrupt_request)) {
        int interrupt_request;
        interrupt_request = cpu->interrupt_request;
        if (unlikely(cpu->singlestep_enabled & SSTEP_NOIRQ)) {
            /* Mask out external interrupts for this step. */
            interrupt_request &= ~CPU_INTERRUPT_SSTEP_MASK;
        }
        if (interrupt_request & CPU_INTERRUPT_DEBUG) {
            cpu->interrupt_request &= ~CPU_INTERRUPT_DEBUG;
            cpu->exception_index = EXCP_DEBUG;
            return true;
        }
#if defined(TARGET_I386)
        else if (interrupt_request & CPU_INTERRUPT_INIT) {
            X86CPU *x86_cpu = X86_CPU(cpu);
            CPUArchState *env = &x86_cpu->env;
            //replay_interrupt();
            cpu_svm_check_intercept_param(env, SVM_EXIT_INIT, 0, 0);
            do_cpu_init(x86_cpu);
            cpu->exception_index = EXCP_HALTED;
            return true;
        }
#else
        else if (interrupt_request & CPU_INTERRUPT_RESET) {
            //replay_interrupt();
            cpu_reset(cpu);
            return true;
        }
#endif
        /* The target hook has 3 exit conditions:
           False when the interrupt isn't processed,
           True when it is, and we should restart on a new TB,
           and via longjmp via cpu_loop_exit.  */
        else {
            if (cc->cpu_exec_interrupt(cpu, interrupt_request)) {
                //replay_interrupt();
                cpu->exception_index = -1;
                *last_tb = NULL;
            }
            /* The target hook may have updated the 'cpu->interrupt_request';
             * reload the 'interrupt_request' value */
            interrupt_request = cpu->interrupt_request;
        }
        if (interrupt_request & CPU_INTERRUPT_EXITTB) {
            cpu->interrupt_request &= ~CPU_INTERRUPT_EXITTB;
            /* ensure that no TB jump will be modified as
               the program flow was changed */
            *last_tb = NULL;
        }
    }

    /* Finally, check if we need to exit to the main loop.  */
    if (unlikely(cpu->exit_request)) {
        if (stop_waits(cpu)) {
            cpu_neg(cpu)->icount_decr.u16.high = -1;
            return false;
        }
        cpu->exit_request = 0;
        if (cpu->exception_index == -1) {
            cpu->exception_index = EXCP_INTERRUPT;
        }
        return true;
    }

    return false;
}

static inline void cpu_loop_exec_tb(CPUState *cpu, TranslationBlock *tb,
                                    TranslationBlock **last_tb, int *tb_exit)
{
    struct uc_struct *uc = cpu->uc;
    uintptr_t ret;

    // trace_exec_tb(tb, tb->pc);
    ret = cpu_tb_exec(cpu, tb);
    *tb_exit = ret & TB_EXIT_MASK;
    if (*tb_exit != TB_EXIT_REQUESTED) {
        /* A nonzero return carries the exit number of the last linked
         * block. An indirect jump may return zero. Keep its entry record
         * in that case, as for a nonlocal exit. */
        if (ret) {
            cpu->last_tb_offset = tcg_tb_offset(uc->tcg_ctx, ret);
        }
        *last_tb = *tb_exit == TB_EXIT_UNLINKED
                       ? NULL
                       : (TranslationBlock *)(ret & ~TB_EXIT_MASK);
        return;
    }

    *last_tb = NULL;
    /* Something asked us to stop executing chained TBs; just continue
     * round the main loop. Whatever requested the exit will also have set
     * something else (eg exit_request or interrupt_request) which will be
     * handled by cpu_handle_interrupt. cpu_handle_interrupt will also clear
     * cpu->icount_decr.u16.high. No other instruction counter runs out: the
     * lower half of that word belongs to cpu_publish_run.
     */
}

/* main execution loop */
/* Entered once per run outside the scalar paths. */
QEMU_ALIGNED(64) int cpu_exec(struct uc_struct *uc, CPUState *cpu)
{
    CPUClass *cc = CPU_GET_CLASS(cpu);
    HostFloatModes host_modes;
    int ret;
    // SyncClocks sc = { 0 };

    if (cpu_handle_halt(cpu)) {
        return EXCP_HALTED;
    }

    // rcu_read_lock();

    host_modes = host_float_begin();
    cc->cpu_exec_enter(cpu);
    cpu_publish_run(cpu);

    /* Calculate difference between guest clock and host clock.
     * This delay includes the delay of the last cycle, so
     * what we have to do is sleep until it is 0. As for the
     * advance/delay we gain here, we try to fix it next time.
     */
    // init_delay_params(&sc, cpu);

    // Unicorn: We would like to support nested uc_emu_start calls.
    /* prepare setjmp context for exception handling */
    // if (sigsetjmp(cpu->jmp_env, 0) != 0) {
    if (sigsetjmp(uc->jmp_bufs[uc->nested_level - 1], 0) != 0) {
#if defined(__clang__) || !QEMU_GNUC_PREREQ(4, 6)
        /* Some compilers wrongly smash all local variables after
         * siglongjmp. There were bug reports for gcc 4.5.0 and clang.
         * Reload essential local variables here for those compilers.
         * Newer versions of gcc would complain about this code (-Wclobbered). */
        cc = CPU_GET_CLASS(cpu);
#else /* buggy compiler */
        /* Assert that the compiler does not smash local variables. */
        // g_assert(cpu == current_cpu);
        g_assert(cc == CPU_GET_CLASS(cpu));
#endif /* buggy compiler */

        // A precise SMC restart can unwind an unaligned access's recursive
        // byte stores without returning through their cleanup. The next
        // instruction attempt is not part of that recursive memory access.
        uc->size_recur_mem = 0;
        uc->interpreting = false;
        cpu->uc_insn_state = UC_INSN_STARTS_OVER;
        assert_no_pages_locked();
    }

    /* if an exception is pending, we execute it here */
    while (!cpu_handle_exception(cpu, &ret)) {
        TranslationBlock *last_tb = NULL;
        int tb_exit = 0;

        while (!cpu_handle_interrupt(cpu, &last_tb)) {
            uint32_t cflags = cpu->cflags_next_tb;
            TranslationBlock *tb;

#ifdef TARGET_I386
            if (uc->scalar_entry) {
                uc->scalar_entry = false;
                if (cflags == -1 && x86_run_scalar(cpu)) {
                    cpu->exception_index = EXCP_HLT;
                    break;
                }
                if (unlikely(cpu->exit_request)) {
                    continue;
                }
            }
#endif
            /* When requested, use an exact setting for cflags for the next
               execution.  This is used for icount, precise smc, and stop-
               after-access watchpoints.  Since this request should never
               have CF_INVALID set, -1 is a convenient invalid value that
               does not require tcg headers for cpu_common_reset.  */
            if (cflags == -1) {
                cflags = curr_cflags();
            } else {
                cpu->cflags_next_tb = -1;
            }

            /* A counted run must not fetch the instruction behind its last
             * one merely to reach the count hook. A one-instruction TB also
             * avoids the precise-SMC restart that counts the same store twice
             * before it commits. Guest exceptions are handled by the outer
             * loop before this completed-step boundary is considered. */
            if (uc->emu_count) {
                const uint32_t count_flags = uc_count_cflags(uc);

                if (uc_count_ends(cpu->env_ptr)) {
                    if (count_flags == CF_UC_COUNT) {
                        cpu->exception_index = EXCP_HLT;
                        break;
                    }
                    uc_emu_stop(uc);
                    continue;
                }
                cflags |= count_flags;
                if (uc_use_bounded_step(uc)) {
                    cflags = (cflags & ~CF_COUNT_MASK) | 1;
                }
            }

#ifdef TARGET_I386
            /* Test the live exit before fetching a successor, including
             * a traced block that ended without an embedded halt. A run
             * with several exits looks for them only where there is no
             * block, which would ask at its start. */
            if (!uc->use_exits) {
                CPUX86State *env = cpu->env_ptr;
                if (uc_run_ends(uc, x86_code_address(env))) {
                    cpu->exception_index = EXCP_HLT;
                    break;
                }
            }
#endif
            /* The jump cache is cleared before the first lookup. A run the
             * scalar interpreter carries to its end never gets here. The
             * test reads the CPU's own flag each time: a local variable
             * that lived across the sigsetjmp above made every short run
             * slower. */
            cpu_tb_jmp_cache_ready(cpu);
#ifdef TARGET_HAS_PRECISE_SMC
            if (unlikely(uc->tcg_ctx->dropped_go)) {
                tb_forget_dropped(uc, NULL);
            }
#endif
            tb = tb_find(cpu, last_tb, tb_exit, cflags);
            if (!tb) {
                /* A siglongjmp takes longer than the rest of a short run. */
                cpu->exception_index = EXCP_HLT;
                break;
            }
            if (unlikely(cpu->exit_request) && !stop_waits(cpu)) {
                continue;
            }
            cpu_loop_exec_tb(cpu, tb, &last_tb, &tb_exit);
            /* Try to align the host and virtual clocks
               if the guest is in advance */
            // align_clocks(&sc, cpu);
        }
    }

    // Unicorn: Clear any TCG exit flag that might have been left set by exit requests
    uc->cpu->tcg_exit_req = 0;

    cc->cpu_exec_exit(cpu);
    host_float_end(host_modes);
    // rcu_read_unlock();

    return ret;
}
