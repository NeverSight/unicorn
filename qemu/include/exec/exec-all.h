/*
 * internal execution defines for qemu
 *
 *  Copyright (c) 2003 Fabrice Bellard
 * Modified by NeverD contributors, 2026-12-29: memory callbacks at translation.
 * Modified by NeverD contributors, 2026-12-19: identify counted and exit-dependent TBs.
 * Modified by NeverD contributors, 2026-12-24: the bytes of a page that hold
 * no translated code; x86 blocks that check the run's end they hold.
 * Modified by NeverD contributors, 2026-12-25: what a flush compares of a
 * block; what translated code asks, and the state a block begins with.
 * Modified by NeverD contributors, 2026-12-26: the exit flag that another
 * thread raises.
 * Modified by NeverD contributors, 2026-12-27: code in pages with several
 * protections; a flush of a page whatever its tag; tb_unlink_pages.
 * Modified by NeverD contributors, 2026-12-28: every block has the same
 * cluster; tb_next_page; tlb_place_for, tlb_place_missed, tlb_places_free.
 * Modified by NeverD contributors, 2026-12-29: blocks that run go over to the
 * copy of their page; tb_forget_dropped; tlb_page_alone and tlb_place_counted;
 * indirect branches that are linked; the exits of a block, and its parts.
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

#ifndef EXEC_ALL_H
#define EXEC_ALL_H

#include "hw/core/cpu.h"
#include "exec/tb-context.h"
#include "exec/cpu_ldst.h"
#include "sysemu/cpus.h"

/* allow to see translation results - the slowdown should be negligible, so we leave it */
#define DEBUG_DISAS

/* Page tracking code uses ram addresses in system mode, and virtual
   addresses in userspace mode.  Define tb_page_addr_t to be an appropriate
   type.  */
typedef ram_addr_t tb_page_addr_t;
#define TB_PAGE_ADDR_FMT RAM_ADDR_FMT

#include "qemu/log.h"

void gen_intermediate_code(CPUState *cpu, TranslationBlock *tb, int max_insns);
void restore_state_to_opc(CPUArchState *env, TranslationBlock *tb,
                          const target_ulong *data);

/**
 * cpu_restore_state:
 * @cpu: the vCPU state is to be restore to
 * @searched_pc: the host PC the fault occurred at
 * @will_exit: true if the TB executed will be interrupted after some
               cpu adjustments. Required for maintaining the correct
               icount valus
 * @return: true if state was restored, false otherwise
 *
 * Attempt to restore the state for a fault occurring in translated
 * code. If the searched_pc is not in translated code no state is
 * restored and the function returns false.
 */
bool cpu_restore_state(CPUState *cpu, uintptr_t searched_pc, bool will_exit);

void QEMU_NORETURN cpu_loop_exit_noexc(CPUState *cpu);
TranslationBlock *tb_gen_code(CPUState *cpu,
                              target_ulong pc, target_ulong cs_base,
                              uint32_t flags, int cflags, bool requested);

void QEMU_NORETURN cpu_loop_exit(CPUState *cpu);
void QEMU_NORETURN cpu_loop_exit_restore(CPUState *cpu, uintptr_t pc);
void QEMU_NORETURN cpu_loop_exit_atomic(CPUState *cpu, uintptr_t pc);

/**
 * cpu_loop_exit_requested:
 * @cpu: The CPU state to be tested
 *
 * Indicate if somebody asked for a return of the CPU to the main loop
 * (e.g., via cpu_exit() or cpu_interrupt()).
 *
 * This is helpful for architectures that support interruptible
 * instructions. After writing back all state to registers/memory, this
 * call can be used to check if it makes sense to return to the main loop
 * or to continue executing the interruptible instruction.
 */
static inline bool cpu_loop_exit_requested(CPUState *cpu)
{
    return (int32_t)cpu_neg(cpu)->icount_decr.u32 < 0;
}

/* Puts the exit flag down and returns whether a stop is asked for, which
 * raises it again. Any thread can ask for one (uc_emu_stop): it sets the
 * request first and raises the flag then, once. So whoever puts the flag down
 * looks at the request behind that. */
static inline bool cpu_take_exit_flag(CPUState *cpu)
{
    cpu_neg(cpu)->icount_decr.u16.high = 0;
    smp_mb();
    if (likely(!cpu->uc->stop_request)) {
        return false;
    }
    cpu_neg(cpu)->icount_decr.u16.high = -1;
    return true;
}

/* Whether the exit flag is up for no reason: no request, no interrupt, and no
 * fetch that has failed. A run can end by a stop before the thread that has
 * asked for it raises the flag, which is then up in the next run. Nothing
 * leaves its block for that: the hooks of the instruction there have been
 * called. */
static inline bool cpu_exit_flag_is_late(CPUState *cpu)
{
    const struct uc_struct *uc = cpu->uc;

    return !uc_requests(uc) && !uc->invalid_error &&
           cpu->exception_index == -1 && !cpu->interrupt_request &&
           !cpu_take_exit_flag(cpu);
}

/* Puts what translated code asks before it goes on beside the CPU state: a
 * run publishes it when it starts, and when a run in one of its callbacks
 * has ended. A callback that changes the exits or the hooks does as well. */
static inline void cpu_publish_run(CPUState *cpu)
{
    const struct uc_struct *uc = cpu->uc;
    CPUNegativeOffsetState *neg = cpu_neg(cpu);

#ifdef TARGET_I386
    neg->x86_fast_guard = uc->nested_level != 1 || uc->use_exits ||
                          uc->active_hook_entries;
#endif
    /* Blocks read it together with the half that asks for an exit, and a
     * load of both waits for a store to one of them. */
    if (neg->icount_decr.u16.low != uc->use_exits) {
        neg->icount_decr.u16.low = uc->use_exits;
    }
    if (uc->nested_level) {
        neg->run_exit = uc->exits[uc->nested_level - 1];
    }
}

/* What translated code asks (uc_ask). A block asks for a stop and for the
 * end of the run at its start; the code behind an access or a hook asks for
 * a stop and for a PC that a callback wrote. */
enum {
    UC_ASK_STOP = 0,
    UC_ASK_SLOT = 1,    /* in a delay slot, where a stop waits for its end */
    UC_ASK_NEW_PC = 2,  /* where a stop waits, but not a new PC */
    UC_ASK_ENTRY = 4,   /* also whether the run ends at PC */
#ifdef TARGET_I386
    UC_ASK_INSN = 8,    /* behind an instruction that a hook has supplied; PC
                         * is the next one */
    UC_ASK_BAKED = 16,  /* whether a block with the halt at PC in it is still
                         * the one to run */
#endif
};

/* uc_fetch_again_t */
bool uc_fetch_again(struct uc_struct *uc, uintptr_t retaddr,
                    enum uc_fetched what);

void uc_ask(CPUArchState *env, target_ulong pc, uint32_t what,
            uintptr_t retaddr);

void cpu_reloading_memory_map(void);
/**
 * cpu_address_space_init:
 * @cpu: CPU to add this address space to
 * @asidx: integer index of this address space
 * @mr: the root memory region of address space
 *
 * Add the specified address space to the CPU's cpu_ases list.
 * The address space added with @asidx 0 is the one used for the
 * convenience pointer cpu->as.
 * The target-specific code which registers ASes is responsible
 * for defining what semantics address space 0, 1, 2, etc have.
 *
 * Before the first call to this function, the caller must set
 * cpu->num_ases to the total number of address spaces it needs
 * to support.
 */
void cpu_address_space_init(CPUState *cpu, int asidx, MemoryRegion *mr);

/* cputlb.c */
/**
 * tlb_init - initialize a CPU's TLB
 * @cpu: CPU whose TLB should be initialized
 */
void tlb_init(CPUState *cpu);
/**
 * tlb_flush_page:
 * @cpu: CPU whose TLB should be flushed
 * @addr: virtual address of page to be flushed
 *
 * Flush one page from the TLB of the specified CPU, for all
 * MMU indexes.
 */
void tlb_flush_page(CPUState *cpu, target_ulong addr);
/**
 * tlb_flush_page_all_cpus:
 * @cpu: src CPU of the flush
 * @addr: virtual address of page to be flushed
 *
 * Flush one page from the TLB of the specified CPU, for all
 * MMU indexes.
 */
void tlb_flush_page_all_cpus(CPUState *src, target_ulong addr);
/**
 * tlb_flush_page_all_cpus_synced:
 * @cpu: src CPU of the flush
 * @addr: virtual address of page to be flushed
 *
 * Flush one page from the TLB of the specified CPU, for all MMU
 * indexes like tlb_flush_page_all_cpus except the source vCPUs work
 * is scheduled as safe work meaning all flushes will be complete once
 * the source vCPUs safe work is complete. This will depend on when
 * the guests translation ends the TB.
 */
void tlb_flush_page_all_cpus_synced(CPUState *src, target_ulong addr);
/**
 * tlb_flush:
 * @cpu: CPU whose TLB should be flushed
 *
 * Flush the entire TLB for the specified CPU. Most CPU architectures
 * allow the implementation to drop entries from the TLB at any time
 * so this is generally safe. If more selective flushing is required
 * use one of the other functions for efficiency.
 */
void tlb_flush(CPUState *cpu);
/**
 * tlb_flush_all_cpus:
 * @cpu: src CPU of the flush
 */
void tlb_flush_all_cpus(CPUState *src_cpu);
/**
 * tlb_flush_all_cpus_synced:
 * @cpu: src CPU of the flush
 *
 * Like tlb_flush_all_cpus except this except the source vCPUs work is
 * scheduled as safe work meaning all flushes will be complete once
 * the source vCPUs safe work is complete. This will depend on when
 * the guests translation ends the TB.
 */
void tlb_flush_all_cpus_synced(CPUState *src_cpu);
/**
 * tlb_flush_page_by_mmuidx:
 * @cpu: CPU whose TLB should be flushed
 * @addr: virtual address of page to be flushed
 * @idxmap: bitmap of MMU indexes to flush
 *
 * Flush one page from the TLB of the specified CPU, for the specified
 * MMU indexes.
 */
void tlb_flush_page_by_mmuidx(CPUState *cpu, target_ulong addr,
                              uint16_t idxmap);
/**
 * tlb_flush_page_bits_by_mmuidx:
 * @bits: number of low bits of an address that tell pages apart
 *
 * Like tlb_flush_page_by_mmuidx, for a page that programs access with
 * different tags in the bits above.
 */
void tlb_flush_page_bits_by_mmuidx(CPUState *cpu, target_ulong addr,
                                   uint16_t idxmap, unsigned bits);
/**
 * tlb_flush_page_by_mmuidx_all_cpus:
 * @cpu: Originating CPU of the flush
 * @addr: virtual address of page to be flushed
 * @idxmap: bitmap of MMU indexes to flush
 *
 * Flush one page from the TLB of all CPUs, for the specified
 * MMU indexes.
 */
void tlb_flush_page_by_mmuidx_all_cpus(CPUState *cpu, target_ulong addr,
                                       uint16_t idxmap);
/**
 * tlb_flush_page_by_mmuidx_all_cpus_synced:
 * @cpu: Originating CPU of the flush
 * @addr: virtual address of page to be flushed
 * @idxmap: bitmap of MMU indexes to flush
 *
 * Flush one page from the TLB of all CPUs, for the specified MMU
 * indexes like tlb_flush_page_by_mmuidx_all_cpus except the source
 * vCPUs work is scheduled as safe work meaning all flushes will be
 * complete once  the source vCPUs safe work is complete. This will
 * depend on when the guests translation ends the TB.
 */
void tlb_flush_page_by_mmuidx_all_cpus_synced(CPUState *cpu, target_ulong addr,
                                              uint16_t idxmap);
/**
 * tlb_flush_by_mmuidx:
 * @cpu: CPU whose TLB should be flushed
 * @wait: If true ensure synchronisation by exiting the cpu_loop
 * @idxmap: bitmap of MMU indexes to flush
 *
 * Flush all entries from the TLB of the specified CPU, for the specified
 * MMU indexes.
 */
void tlb_flush_by_mmuidx(CPUState *cpu, uint16_t idxmap);
/**
 * tlb_flush_by_mmuidx_all_cpus:
 * @cpu: Originating CPU of the flush
 * @idxmap: bitmap of MMU indexes to flush
 *
 * Flush all entries from all TLBs of all CPUs, for the specified
 * MMU indexes.
 */
void tlb_flush_by_mmuidx_all_cpus(CPUState *cpu, uint16_t idxmap);
/**
 * tlb_flush_by_mmuidx_all_cpus_synced:
 * @cpu: Originating CPU of the flush
 * @idxmap: bitmap of MMU indexes to flush
 *
 * Flush all entries from all TLBs of all CPUs, for the specified
 * MMU indexes like tlb_flush_by_mmuidx_all_cpus except except the source
 * vCPUs work is scheduled as safe work meaning all flushes will be
 * complete once  the source vCPUs safe work is complete. This will
 * depend on when the guests translation ends the TB.
 */
void tlb_flush_by_mmuidx_all_cpus_synced(CPUState *cpu, uint16_t idxmap);
/**
 * tlb_set_page_with_attrs:
 * @cpu: CPU to add this TLB entry for
 * @vaddr: virtual address of page to add entry for
 * @paddr: physical address of the page
 * @attrs: memory transaction attributes
 * @prot: access permissions (PAGE_READ/PAGE_WRITE/PAGE_EXEC bits)
 * @mmu_idx: MMU index to insert TLB entry for
 * @size: size of the page in bytes
 *
 * Add an entry to this CPU's TLB (a mapping from virtual address
 * @vaddr to physical address @paddr) with the specified memory
 * transaction attributes. This is generally called by the target CPU
 * specific code after it has been called through the tlb_fill()
 * entry point and performed a successful page table walk to find
 * the physical address and attributes for the virtual address
 * which provoked the TLB miss.
 *
 * At most one entry for a given virtual address is permitted. Only a
 * single TARGET_PAGE_SIZE region is mapped; the supplied @size is only
 * used by tlb_flush_page.
 */
void tlb_set_page_with_attrs(CPUState *cpu, target_ulong vaddr,
                             hwaddr paddr, MemTxAttrs attrs,
                             int prot, int mmu_idx, target_ulong size);
/* tlb_set_page:
 *
 * This function is equivalent to calling tlb_set_page_with_attrs()
 * with an @attrs argument of MEMTXATTRS_UNSPECIFIED. It's provided
 * as a convenience for CPUs which don't use memory transaction attributes.
 */
void tlb_set_page(CPUState *cpu, target_ulong vaddr,
                  hwaddr paddr, int prot,
                  int mmu_idx, target_ulong size);
void *probe_access(CPUArchState *env, target_ulong addr, int size,
                   MMUAccessType access_type, int mmu_idx, uintptr_t retaddr);

static inline void *probe_write(CPUArchState *env, target_ulong addr, int size,
                                int mmu_idx, uintptr_t retaddr)
{
    return probe_access(env, addr, size, MMU_DATA_STORE, mmu_idx, retaddr);
}

static inline void *probe_read(CPUArchState *env, target_ulong addr, int size,
                               int mmu_idx, uintptr_t retaddr)
{
    return probe_access(env, addr, size, MMU_DATA_LOAD, mmu_idx, retaddr);
}

#define CODE_GEN_ALIGN           16 /* must be >= of the size of a icache line */

/* Estimated block size for TB allocation.  */
/* ??? The following is based on a 2015 survey of x86_64 host output.
   Better would seem to be some sort of dynamically sized TB array,
   adapting to the block sizes actually being produced.  */
#define CODE_GEN_AVG_BLOCK_SIZE 400

/*
 * Translation Cache-related fields of a TB.
 * This struct exists just for convenience; we keep track of TB's in a binary
 * search tree, and the only fields needed to compare TB's in the tree are
 * @ptr and @size.
 * Note: the address of search data can be obtained by adding @size to @ptr.
 */
struct tb_tc {
    void *ptr;    /* pointer to the translated code */
    size_t size;
};

/* A jump out of the middle of a block: a conditional branch behind which the
 * block goes on. The fields are those of the two exits at its end. */
typedef struct TBSideExit {
    uintptr_t jmp_list_next;
    uintptr_t jmp_dest;
    uint32_t jmp_insn_offset;
    uint32_t jmp_reset_offset;
    /* Where the block goes on, right behind the conditional jump that leads
     * out of it; 0 for the jump of a loop to its next turn. */
    uint32_t next_offset;
} TBSideExit;

struct TranslationBlock {
    target_ulong pc;   /* simulated PC corresponding to this block (EIP + CS base) */
    target_ulong cs_base; /* CS base for this block */
    uint32_t flags; /* flags defining in which context the code was generated */
    uint16_t size;      /* size of target code for this block (1 <=
                           size <= TARGET_PAGE_SIZE) */
    uint16_t icount;
    uint32_t cflags;    /* compile flags */
#define CF_COUNT_MASK  0x00007fff
#define CF_LAST_IO     0x00008000 /* Last insn may be an IO access.  */
#define CF_NOCACHE     0x00010000 /* To be freed after execution */
#define CF_USE_ICOUNT  0x00020000
#define CF_INVALID     0x00040000 /* TB is stale. Set with @jmp_lock held */
#define CF_PARALLEL    0x00080000 /* Generate code for a parallel context */
#define CF_UC_COUNT    0x00100000 /* Charge the x86 instruction budget at entry */
#define CF_UC_COUNT_HOOK 0x00200000 /* Charge via an instruction callback */
/* Translation property only, not part of the cache key. */
#define CF_UC_EXIT     0x00400000 /* Contains a synthetic x86 exit */
/* On a 64-bit host an x86 block with the halt of a run in it asks at each
 * entry whether its address still ends the run, and so outlives the runs
 * that end elsewhere (helper_x86_check_baked_exit). The question is one
 * 64-bit constant that the translator fills in. On other hosts such a
 * block is dropped when the end of the run changes, as on other targets. */
#if defined(TARGET_I386) && HOST_LONG_BITS == 64
#define UC_X86_BAKED_EXIT_CHECK 1
#endif
#define CF_CLUSTER_MASK 0xff000000 /* Top 8 bits are cluster ID */
#define CF_CLUSTER_SHIFT 24
/* Every block has the same one: there is one CPU, and it is in no cluster. */
#define CF_UC_CLUSTER ((uint32_t)UNASSIGNED_CLUSTER_INDEX << CF_CLUSTER_SHIFT)
/* cflags' mask for hashing/comparison */
#define CF_HASH_MASK   \
    (CF_COUNT_MASK | CF_LAST_IO | CF_USE_ICOUNT | CF_PARALLEL | \
     CF_UC_COUNT | CF_UC_COUNT_HOOK | CF_CLUSTER_MASK)

    /* Per-vCPU dynamic tracing state used to generate this TB */
    uint32_t trace_vcpu_dstate;

    struct tb_tc tc;

    /* first and second physical page containing code. The lower bit
       of the pointer tells the index in page_next[].
       The list is protected by the TB's page('s) lock(s) */
    uintptr_t page_next[2];
    tb_page_addr_t page_addr[2];

    /* The following data are used to directly call another TB from
     * the code of this one. This can be done either by emitting direct or
     * indirect native jump instructions. These jumps are reset so that the TB
     * just continues its execution. The TB can be linked to another one by
     * setting one of the jump targets (or patching the jump instruction). Only
     * two of such jumps are supported.
     */
    uint16_t jmp_reset_offset[2]; /* offset of original jump target */
#ifdef TARGET_I386
    /* Extra source coverage for a guarded loop, in the same guest page.
     * Keep size/icount unchanged for callbacks and public TB queries. */
    uint16_t x86_loop_size;
    uint8_t x86_loop_icount; /* Guest instructions per budgeted iteration. */
    uint8_t x86_loop_before; /* Same-page header immediately before pc. */
    target_ulong x86_linked_pc; /* Full virtual PC of the indirect exit. */
#endif
#define TB_JMP_RESET_OFFSET_INVALID 0xffff /* indicates no jump generated */
    uintptr_t jmp_target_arg[2];  /* target address or offset */

    /*
     * Each TB has a NULL-terminated list (jmp_list_head) of incoming jumps.
     * Each TB can have two outgoing jumps, and therefore can participate
     * in two lists. The list entries are kept in jmp_list_next[2]. The least
     * significant bit (LSB) of the pointers in these lists is used to encode
     * which of the two list entries is to be used in the pointed TB.
     *
     * List traversals are protected by jmp_lock. The destination TB of each
     * outgoing jump is kept in jmp_dest[] so that the appropriate jmp_lock
     * can be acquired from any origin TB.
     *
     * jmp_dest[] are tagged pointers as well. The LSB is set when the TB is
     * being invalidated, so that no further outgoing jumps from it can be set.
     *
     * jmp_lock also protects the CF_INVALID cflag; a jump must not be chained
     * to a destination TB that has CF_INVALID set.
     */
    uintptr_t jmp_list_head;
    uintptr_t jmp_list_next[2];
    uintptr_t jmp_dest[2];
    /* The exits in the middle of the block, whose numbers begin with
     * TB_EXIT_SIDE: behind its code. Few blocks have any. */
    TBSideExit *side_exits;
    uint32_t hash;  // unicorn needs this hash to remove this TB from QHT cache
    /* For uc_ctl_flush_tb, which keeps a block whose code is unchanged: the
     * guest bytes the block was made from, as one more than their place in
     * uc->tb_copies, or 0 where they cannot be vouched for; the epoch it was
     * made in; and the one its bytes were last known in to be those in
     * memory. On x86 this structure fills three cache lines. A fourth would
     * be 64 bytes more for each block that runs. */
    uint32_t code_copy;
    uint32_t made_at;
    uint32_t checked_at;
    uint8_t nb_side_exits;
#ifdef TARGET_I386
    /* Register indices plus one. Exit zero owns the direct dependency
     * on a dispatcher. Exit one caches that dispatcher's dynamic target. */
    uint8_t x86_register_jump;
    uint8_t x86_dispatch_reg;
    bool x86_dispatch_ready;
    /* Exit zero is an indirect branch that is linked to where it went first,
     * and what it may still spend on that. */
    bool x86_learned_exit;
    uint8_t x86_link_budget;
#define X86_LINK_BUDGET 64
    bool x86_page_target;
#endif
    bool unwatched; /* Compiled without callbacks on successful accesses. */
#ifdef TARGET_I386
    TranslationBlock *x86_page_next;
#endif
};

/* The fields of the exit N of a block, wherever they are. */
static inline uintptr_t *tb_jmp_list_next(TranslationBlock *tb, unsigned n)
{
    return likely(n < TB_EXIT_SIDE)
               ? &tb->jmp_list_next[n]
               : &tb->side_exits[n - TB_EXIT_SIDE].jmp_list_next;
}

static inline uintptr_t *tb_jmp_dest(TranslationBlock *tb, unsigned n)
{
    return likely(n < TB_EXIT_SIDE)
               ? &tb->jmp_dest[n]
               : &tb->side_exits[n - TB_EXIT_SIDE].jmp_dest;
}

/* TB has not run: the CPU is where it begins. A linked jump to it does not
 * write the PC, nor what else the block is known by. */
static inline void cpu_begin_at_tb(CPUState *cpu, TranslationBlock *tb)
{
    CPUClass *cc = CPU_GET_CLASS(cpu);

    if (cc->synchronize_from_tb) {
        cc->synchronize_from_tb(cpu, tb);
    } else {
        assert(cc->set_pc);
        cc->set_pc(cpu, tb->pc);
    }
}

// extern bool parallel_cpus;

/* Hide the atomic_read to make code a little easier on the eyes */
static inline uint32_t tb_cflags(const TranslationBlock *tb)
{
    return tb->cflags;
}

static inline unsigned tb_code_before(const TranslationBlock *tb)
{
#ifdef TARGET_I386
    return tb->x86_loop_before;
#else
    return 0;
#endif
}

/* Bytes at and after the public entry. Any earlier bytes stay on page 0. */
static inline unsigned tb_code_span(const TranslationBlock *tb)
{
#ifdef TARGET_I386
    if (tb->x86_loop_size) {
        return tb->x86_loop_size;
    }
#endif
    return tb->size;
}

static inline bool tb_covers_code(const TranslationBlock *tb, target_ulong pc)
{
    unsigned before = tb_code_before(tb);
    return pc - (tb->pc - before) < tb_code_span(tb) + before;
}

/* current cflags for hashing/comparison */
static inline uint32_t curr_cflags(void)
{
    return 0;
}

/* TranslationBlock invalidate API */
void tb_invalidate_phys_addr(AddressSpace *as, hwaddr addr, MemTxAttrs attrs);
#ifdef TARGET_I386
bool tb_page_code_free_range(struct uc_struct *uc, tb_page_addr_t addr,
                             unsigned *first, unsigned *end);
void tb_forget_dropped(struct uc_struct *uc, const TranslationBlock *running);
#endif
void tb_flush(CPUState *cpu);
void tb_phys_invalidate(TCGContext *tcg_ctx, TranslationBlock *tb, tb_page_addr_t page_addr);
/* Whether TB may run after a flush asked for by uc_ctl: its code and that
 * of the blocks it is linked to is compared with memory, once per flush.
 * A block whose code has changed is dropped. */
bool tb_check_code(struct uc_struct *uc, TranslationBlock *tb);
/* What hooks are told of the block that LEFT names, with the number of the
 * exit that was taken. Of one that goes on behind conditional jumps, which
 * is from before there were hooks, it is the part that was left. */
void tb_part_left(uintptr_t left, uc_tb *told);
/* The page that a block at PC with FLAGS goes on in. */
static inline target_ulong tb_next_page(struct uc_struct *uc, target_ulong pc,
                                        uint32_t flags)
{
    const target_ulong page = (pc & TARGET_PAGE_MASK) + TARGET_PAGE_SIZE;

#ifdef TARGET_I386
    /* Outside 64-bit code linear addresses have 32 bits. */
    if (!(flags & HF_CS64_MASK)) {
        return (uint32_t)page;
    }
#endif
    return page;
}

TranslationBlock *tb_htable_lookup(CPUState *cpu, target_ulong pc,
                                   target_ulong cs_base, uint32_t flags,
                                   uint32_t cf_mask);
void tb_set_jmp_target(TranslationBlock *tb, int n, uintptr_t addr);
/* No JIT write-protection transition is needed on other hosts. Keep
 * that case visible at call sites, including non-LTO library builds. */
#ifdef HAVE_PTHREAD_JIT_PROTECT
void tb_exec_lock(struct uc_struct*);
void tb_exec_unlock(struct uc_struct*);
#else
static inline void tb_exec_lock(struct uc_struct *uc) { (void)uc; }
static inline void tb_exec_unlock(struct uc_struct *uc) { (void)uc; }
#endif

/* GETPC is the true target of the return instruction that we'll execute.  */
#ifdef _MSC_VER
#include <intrin.h>
# define GETPC() (uintptr_t)_ReturnAddress()
#else
# define GETPC() \
    ((uintptr_t)__builtin_extract_return_addr(__builtin_return_address(0)))
#endif

/* The true return address will often point to a host insn that is part of
   the next translated guest insn.  Adjust the address backward to point to
   the middle of the call insn.  Subtracting one would do the job except for
   several compressed mode architectures (arm, mips) which set the low bit
   to indicate the compressed mode; subtracting two works around that.  It
   is also the case that there are no host isas that contain a call insn
   smaller than 4 bytes, so we don't worry about special-casing this.  */
#define GETPC_ADJ   2

#if defined(CONFIG_DEBUG_TCG)
void assert_no_pages_locked(void);
#else
static inline void assert_no_pages_locked(void)
{
}
#endif


/**
 * iotlb_to_section:
 * @cpu: CPU performing the access
 * @index: TCG CPU IOTLB entry
 *
 * Given a TCG CPU IOTLB entry, return the MemoryRegionSection that
 * it refers to. @index will have been initially created and returned
 * by memory_region_section_get_iotlb().
 */
struct MemoryRegionSection *iotlb_to_section(CPUState *cpu,
                                             hwaddr index, MemTxAttrs attrs);

static inline void mmap_lock(void) {}
static inline void mmap_unlock(void) {}

/**
 * get_page_addr_code() - full-system version
 * @env: CPUArchState
 * @addr: guest virtual address of guest code
 *
 * If we cannot translate and execute from the entire RAM page, or if
 * the region is not backed by RAM, returns -1. Otherwise, returns the
 * ram_addr_t corresponding to the guest code at @addr.
 *
 * Note: this function can trigger an exception.
 */
tb_page_addr_t get_page_addr_code(CPUArchState *env, target_ulong addr);

/**
 * get_page_addr_code_hostp() - full-system version
 * @env: CPUArchState
 * @addr: guest virtual address of guest code
 *
 * See get_page_addr_code() (full-system version) for documentation on the
 * return value.
 *
 * Sets *@hostp (when @hostp is non-NULL) as follows.
 * If the return value is -1, sets *@hostp to NULL. Otherwise, sets *@hostp
 * to the host address where @addr's content is kept.
 *
 * Note: this function can trigger an exception.
 */
tb_page_addr_t get_page_addr_code_hostp(CPUArchState *env, target_ulong addr,
                                        void **hostp);

#ifdef TARGET_PROTECTS_SUBPAGES
bool uc_code_in_parts(CPUArchState *env, target_ulong pc);
bool uc_code_goes_on(CPUArchState *env, target_ulong pc);
#endif

void tlb_reset_dirty(CPUState *cpu, uintptr_t start, uintptr_t length);

/* Unicorn: a copy at TO has taken the place of these pages, which a snapshot
 * holds. No block goes on to one of their blocks without a look-up any more.
 * RETADDR is that of the store of the guest behind it, or 0. */
void tb_unlink_pages(struct uc_struct *uc, tb_page_addr_t start,
                     tb_page_addr_t end, tb_page_addr_t to, uintptr_t retaddr);

/* exec.c */
void tb_flush_jmp_cache(CPUState *cpu, target_ulong addr);
#ifdef TCG_TARGET_HAS_RECENT_PAGES
uint32_t tlb_place_for(CPUArchState *env, int mmu_idx, bool store,
                       uint32_t behind, uint32_t key, uint32_t value,
                       uint64_t pc, bool *counts);
void tlb_place_missed(CPUArchState *env, uint32_t at, const uintptr_t *from);
void tlb_place_counted(CPUArchState *env, uint32_t at, const uintptr_t *from);
void tlb_page_alone(CPUArchState *env, uint32_t at, uint32_t mmu_idx);
void tlb_places_free(TCGContext *s);
#endif
#ifdef TARGET_I386
void x86_unlink_pages(CPUState *cpu);
#endif

MemoryRegionSection *
address_space_translate_for_iotlb(CPUState *cpu, int asidx, hwaddr addr,
                                  hwaddr *xlat, hwaddr *plen,
                                  MemTxAttrs attrs, int *prot);
hwaddr memory_region_section_get_iotlb(CPUState *cpu,
                                       MemoryRegionSection *section);

#endif
