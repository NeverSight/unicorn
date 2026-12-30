/* Modified by NeverD contributors, 2026-12-29: pending code changes and memory
 * callbacks installed in a running block. Share requests to refetch code. */
/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */

/* Modified by NeverD contributors, 2026-12-19: execution state and contexts. */
/* Modified by NeverD contributors, 2026-12-23: the flag for register access in a context. */
/* Modified by NeverD contributors, 2026-12-24: the general registers and the run a callback started;
   the exit lookup out of line; the blocks kept for the exits uc_ctl sets; the last page with code
   that was written. */
/* Modified by NeverD contributors, 2026-12-25: the epochs of uc_ctl_flush_tb;
   the count of RAM blocks that share host storage; the state of the code
   around a callback that starts a run.
   Modified by NeverD contributors, 2026-12-26: whether a counted run has
   executed its last instruction; the range of a hook in one comparison.
   Modified by NeverD contributors, 2026-12-27: where the CPU state lies, in an
   engine and in a context; the count of the regions that were taken away; what
   a snapshot holds.
   Modified by NeverD contributors, 2026-12-29: who asks for the copy of a
   page; the numbers of the memory snapshots; contexts hold the state only; the
   block that a new edge comes from; hooks that are told of blocks or of what
   is in them. */

#ifndef UC_PRIV_H
#define UC_PRIV_H

#include "unicorn/platform.h"
#include <stdio.h>

#include "qemu.h"
#include "unicorn/unicorn.h"
#include "list.h"

// The max recursive nested uc_emu_start levels
#define UC_MAX_NESTED_LEVEL (64)

// These are masks of supported modes for each cpu/arch.
// They should be updated when changes are made to the uc_mode enum typedef.
#define UC_MODE_ARM_MASK                                                       \
    (UC_MODE_ARM | UC_MODE_THUMB | UC_MODE_LITTLE_ENDIAN | UC_MODE_MCLASS |    \
     UC_MODE_ARM926 | UC_MODE_ARM946 | UC_MODE_ARM1176 | UC_MODE_BIG_ENDIAN |  \
     UC_MODE_ARMBE8)
#define UC_MODE_MIPS_MASK                                                      \
    (UC_MODE_MIPS32 | UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN |                 \
     UC_MODE_BIG_ENDIAN)
#define UC_MODE_X86_MASK                                                       \
    (UC_MODE_16 | UC_MODE_32 | UC_MODE_64 | UC_MODE_LITTLE_ENDIAN)
#define UC_MODE_PPC_MASK (UC_MODE_PPC32 | UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN)
#define UC_MODE_SPARC_MASK                                                     \
    (UC_MODE_SPARC32 | UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN)
#define UC_MODE_M68K_MASK (UC_MODE_BIG_ENDIAN)
#define UC_MODE_RISCV_MASK                                                     \
    (UC_MODE_RISCV32 | UC_MODE_RISCV64 | UC_MODE_LITTLE_ENDIAN)
#define UC_MODE_S390X_MASK (UC_MODE_BIG_ENDIAN)
#define UC_MODE_TRICORE_MASK (UC_MODE_LITTLE_ENDIAN)

#define ARR_SIZE(a) (sizeof(a) / sizeof(a[0]))

#define READ_QWORD(x) ((uint64_t)x)
#define READ_DWORD(x) (x & 0xffffffff)
#define READ_WORD(x) (x & 0xffff)
#define READ_BYTE_H(x) ((x & 0xffff) >> 8)
#define READ_BYTE_L(x) (x & 0xff)
#define WRITE_DWORD(x, w) (x = (x & ~0xffffffffLL) | (w & 0xffffffff))
#define WRITE_WORD(x, w) (x = (x & ~0xffff) | (w & 0xffff))
#define WRITE_BYTE_H(x, b) (x = (x & ~0xff00) | ((b & 0xff) << 8))
#define WRITE_BYTE_L(x, b) (x = (x & ~0xff) | (b & 0xff))

struct TranslationBlock;

// Place the struct here since we need it in uc.c
typedef struct _mmio_cbs {
    uc_cb_mmio_read_t read;
    void *user_data_read;
    uc_cb_mmio_write_t write;
    void *user_data_write;
    MemoryRegionOps ops;
} mmio_cbs;

typedef uc_err (*query_t)(struct uc_struct *uc, uc_query_type type,
                          size_t *result);

/* The context register functions add this to the mode they pass: the state
 * is then a context's copy of the CPU state, with no CPU around it, which a
 * register access must keep to. No public mode uses the bit. */
#define UC_MODE_CONTEXT_REGS (1 << 29)

typedef uc_err (*reg_read_t)(void *env, int mode, unsigned int regid,
                             void *value, size_t *size);
typedef uc_err (*reg_write_t)(void *env, int mode, unsigned int regid,
                              const void *value, size_t *size, int *setpc);

typedef struct {
    reg_read_t read;
    reg_write_t write;
} context_reg_rw_t;

typedef void (*reg_reset_t)(struct uc_struct *uc);

typedef bool (*uc_write_mem_t)(AddressSpace *as, MemoryRegion *mr, hwaddr addr,
                               const uint8_t *buf, hwaddr len);

typedef bool (*uc_read_mem_t)(AddressSpace *as, hwaddr addr, uint8_t *buf,
                              hwaddr len);

typedef bool (*uc_read_mem_virtual_t)(struct uc_struct *uc, vaddr addr,
                                      uint32_t prot, uint8_t *buf, int len);

typedef bool (*uc_virtual_to_physical_t)(struct uc_struct *uc, vaddr addr,
                                      uint32_t prot, uint64_t *res);

typedef MemoryRegion *(*uc_mem_cow_t)(struct uc_struct *uc,
                                      MemoryRegion *current, hwaddr begin,
                                      size_t size, uintptr_t retaddr);

typedef void (*uc_args_void_t)(void *);

typedef void (*uc_args_uc_t)(struct uc_struct *);
typedef void (*uc_args_int_uc_t)(struct uc_struct *);

typedef void (*uc_args_uc_long_t)(struct uc_struct *, uint32_t);

typedef void (*uc_args_uc_u64_t)(struct uc_struct *, uint64_t addr);

typedef uint64_t (*uc_get_pc_t)(struct uc_struct *);

/* A callback may have taken away the memory of the instruction that the run
 * is about to execute. Fetches it again and returns true if that succeeds.
 * RETADDR is the host address in its block. The interpreter has none: it
 * passes UC_NO_RETADDR, or UC_NO_CATCH where nothing catches the exception of
 * a fetch that fails. The function returns false then, for the run to leave. */
enum uc_fetched {
    UC_FETCH_INSN,  /* the instruction at RETADDR */
    UC_FETCH_BLOCK, /* the first one of the block, which is not charged yet */
    UC_FETCH_NEXT,  /* the successor, already in the CPU state */
    UC_FETCH_STATE, /* the one that the CPU has the state of. The flags of it
                     * may be what a callback wrote. */
};
typedef bool (*uc_fetch_again_t)(struct uc_struct *uc, uintptr_t retaddr,
                                 enum uc_fetched what);
#define UC_NO_RETADDR 0
#define UC_NO_CATCH 1

/* In a helper, the host address in the block that calls it. */
#ifdef _MSC_VER
#include <intrin.h>
#define UC_RETADDR() ((uintptr_t)_ReturnAddress())
#else
#define UC_RETADDR()                                                          \
    ((uintptr_t)__builtin_extract_return_addr(__builtin_return_address(0)))
#endif

// what a block keeps in the CPU state for itself: see exec/uc_live_state.h
#define UC_BLOCK_STATE_WORDS 3
typedef void (*uc_keep_block_state_t)(struct uc_struct *uc, uint64_t *state,
                                      bool load);

/* What the code around a callback goes on with, and a run started by the
 * callback overwrites. */
struct uc_outer_code {
    uint64_t pc;
    uint64_t block_state[UC_BLOCK_STATE_WORDS];
    bool new_pc; // the callback had written that PC: leave the block for it
};

typedef MemoryRegion *(*uc_args_uc_ram_size_t)(struct uc_struct *, hwaddr begin,
                                               size_t size, uint32_t perms);

typedef MemoryRegion *(*uc_args_uc_ram_size_ptr_t)(struct uc_struct *,
                                                   hwaddr begin, size_t size,
                                                   uint32_t perms, void *ptr);

struct uc_ram_slice {
    ram_addr_t offset;
    ram_addr_t size;
    MemoryRegion *region;
};

typedef bool (*uc_split_ram_t)(MemoryRegion *mr, struct uc_ram_slice *slices,
                               unsigned count);
typedef void (*uc_mem_unmap_t)(struct uc_struct *, MemoryRegion *mr);

typedef MemoryRegion *(*uc_memory_mapping_t)(struct uc_struct *, hwaddr addr);

typedef void (*uc_memory_filter_t)(MemoryRegion *, int32_t);

typedef bool (*uc_flatview_copy_t)(struct uc_struct *, FlatView *, FlatView *,
                                   bool);

typedef void (*uc_protect_ram_t)(MemoryRegion *mr, uint32_t perms);

typedef int (*uc_cpus_init)(struct uc_struct *, const char *);

typedef MemoryRegion *(*uc_memory_map_io_t)(struct uc_struct *uc,
                                            ram_addr_t begin, size_t size,
                                            uc_cb_mmio_read_t read_cb,
                                            uc_cb_mmio_write_t write_cb,
                                            void *user_data_read,
                                            void *user_data_write);

// which interrupt should make emulation stop?
typedef bool (*uc_args_int_t)(struct uc_struct *uc, int intno);

// validate if Unicorn supports hooking a given instruction
typedef bool (*uc_insn_hook_validate)(uint32_t insn_enum);

typedef bool (*uc_opcode_hook_validate_t)(uint32_t op, uint32_t flags);

// init target page
typedef void (*uc_target_page_init)(struct uc_struct *);

// soft float init
typedef void (*uc_softfloat_initialize)(void);

// tcg flush softmmu tlb
typedef void (*uc_tcg_flush_tlb)(struct uc_struct *uc);

// Invalidate the TB at given address
typedef void (*uc_invalidate_tb_t)(struct uc_struct *uc, uint64_t start,
                                   size_t len);

// Request generating TB at given address
typedef uc_err (*uc_gen_tb_t)(struct uc_struct *uc, uint64_t pc, uc_tb *out_tb);

// tb flush
typedef uc_tcg_flush_tlb uc_tb_flush_t;

typedef uc_err (*uc_set_tlb_t)(struct uc_struct *uc, int mode);

// PAuth sign and strip
typedef uc_err (*uc_pauth_sign_t)(struct uc_struct *uc, uint64_t ptr, int key, uint64_t diversifier, uint64_t *signed_ptr);
typedef uc_err (*uc_pauth_strip_t)(struct uc_struct *uc, uint64_t ptr, int key, uint64_t *stripped_ptr);
typedef uc_err (*uc_pauth_auth_t)(struct uc_struct *uc, uint64_t ptr, int key, uint64_t diversifier, bool *valid);

struct hook {
    int type;       // UC_HOOK_*
    int insn;       // instruction for HOOK_INSN
    int refs;       // reference count to free hook stored in multiple lists
    int op;         // opcode for HOOK_TCG_OPCODE
    int op_flags;   // opcode flags for HOOK_TCG_OPCODE
    bool to_delete; // set to true when the hook is deleted by the user. The
                    // destruction of the hook is delayed.
    uint64_t begin, end; // only trigger if PC or memory access is in this
                         // address (depends on hook type)
    /* The same for HOOK_BOUND_CHECK: the first address and the distance to
     * the last. A hook for every address, begin > end, has 0 and ~0. */
    uint64_t first, span;
    void *callback;      // a uc_cb_* type
    void *user_data;
    uint32_t code_epoch; // when the code hook became visible to translation
};

// Emit a call to this inline hook.
typedef void (*uc_add_inline_hook_t)(struct uc_struct *uc, struct hook *hk,
                                     void **args, int args_len);

// Release cached metadata for an inline hook.
typedef void (*uc_del_inline_hook_t)(struct uc_struct *uc, struct hook *hk);

// Return the size of a CPU context
typedef size_t (*uc_context_size_t)(struct uc_struct *uc);

// Generate a CPU context
typedef uc_err (*uc_context_save_t)(struct uc_struct *uc, uc_context *context);

// Restore a CPU context
typedef uc_err (*uc_context_restore_t)(struct uc_struct *uc,
                                       uc_context *context);

// hook list offsets
//
// The lowest 6 bits are used for hook type index while the others
// are used for hook flags.
//
// mirrors the order of uc_hook_type from include/unicorn/unicorn.h
typedef enum uc_hook_idx {
    UC_HOOK_INTR_IDX,
    UC_HOOK_INSN_IDX,
    UC_HOOK_CODE_IDX,
    UC_HOOK_BLOCK_IDX,
    UC_HOOK_MEM_READ_UNMAPPED_IDX,
    UC_HOOK_MEM_WRITE_UNMAPPED_IDX,
    UC_HOOK_MEM_FETCH_UNMAPPED_IDX,
    UC_HOOK_MEM_READ_PROT_IDX,
    UC_HOOK_MEM_WRITE_PROT_IDX,
    UC_HOOK_MEM_FETCH_PROT_IDX,
    UC_HOOK_MEM_READ_IDX,
    UC_HOOK_MEM_WRITE_IDX,
    UC_HOOK_MEM_FETCH_IDX,
    UC_HOOK_MEM_READ_AFTER_IDX,
    UC_HOOK_INSN_INVALID_IDX,
    UC_HOOK_EDGE_GENERATED_IDX,
    UC_HOOK_TCG_OPCODE_IDX,
    UC_HOOK_TLB_FILL_IDX,
    UC_HOOK_BLOCK_ICOUNT_IDX,
    UC_HOOK_MEM_WRITE_AFTER_IDX,

    UC_HOOK_MAX,
} uc_hook_idx;

// Copy the essential information from TranslationBlock
#define UC_TB_COPY(uc_tb, tb)                                                  \
    do {                                                                       \
        (uc_tb)->pc = tb->pc;                                                  \
        (uc_tb)->icount = tb->icount;                                          \
        (uc_tb)->size = tb->size;                                              \
    } while (0)

// The lowest 6 bits are used for hook type index.
#define UC_HOOK_IDX_MASK ((1 << 6) - 1)

// hook flags
/* The block or instruction runs although a stop is asked for, which waits for
 * the end of a delay slot: every hook is told of it. */
#define UC_HOOK_FLAG_STOP_WAITS (1 << 6)

// The rest of bits are reserved for hook flags.
#define UC_HOOK_FLAG_MASK (~(UC_HOOK_IDX_MASK))

#define HOOK_FOREACH_VAR_DECLARE struct list_item *cur

// for loop macro to loop over hook lists
#define HOOK_FOREACH(uc, hh, idx)                                              \
    for (cur = (uc)->hook[idx##_IDX].head;                                     \
         cur != NULL && ((hh) = (struct hook *)cur->data); cur = cur->next)

// if statement to check hook bounds
#define HOOK_BOUND_CHECK(hh, addr)                                             \
    ((uint64_t)(addr) - (hh)->first <= (hh)->span && !((hh)->to_delete))

#define HOOK_EXISTS(uc, idx) ((uc)->hook[idx##_IDX].head != NULL)
#define HOOK_EXISTS_BOUNDED(uc, idx, addr)                                     \
    _hook_exists_bounded((uc)->hook[idx##_IDX].head, addr)

static inline bool _hook_exists_bounded(struct list_item *cur, uint64_t addr)
{
    while (cur != NULL) {
        if (HOOK_BOUND_CHECK((struct hook *)cur->data, addr))
            return true;
        cur = cur->next;
    }
    return false;
}

// relloc increment, KEEP THIS A POWER OF 2!
#define MEM_BLOCK_INCR 32

typedef struct TargetPageBits TargetPageBits;
typedef struct TCGContext TCGContext;

struct uc_struct {
    uc_arch arch;
    uc_mode mode;
    uc_err errnum; // qemu/cpu-exec.c
    AddressSpace address_space_memory;
    AddressSpace address_space_io;
    query_t query;
    reg_read_t reg_read;
    reg_write_t reg_write;
    reg_reset_t reg_reset;

    uc_write_mem_t write_mem;
    uc_read_mem_t read_mem;
    uc_read_mem_virtual_t read_mem_virtual;
    uc_virtual_to_physical_t virtual_to_physical;
    uc_mem_cow_t memory_cow;
    uc_args_void_t release;  // release resource when uc_close()
    uc_args_uc_u64_t set_pc; // set PC for tracecode
    uc_get_pc_t get_pc;
    uc_keep_block_state_t keep_block_state;
    uc_args_int_t
        stop_interrupt; // check if the interrupt should stop emulation
    uc_memory_map_io_t memory_map_io;

    uc_args_uc_t init_arch, cpu_exec_init_all;
    uc_args_int_uc_t vm_start;
    uc_args_uc_long_t tcg_exec_init;
    uc_args_uc_ram_size_t memory_map;
    uc_args_uc_ram_size_ptr_t memory_map_ptr;
    uc_memory_mapping_t memory_mapping;
    uc_memory_filter_t memory_filter_subregions;
    uc_flatview_copy_t flatview_copy;
    uc_split_ram_t split_ram;
    uc_mem_unmap_t memory_unmap;
    uc_mem_unmap_t memory_moveout;
    uc_mem_unmap_t memory_movein;
    uc_protect_ram_t protect_ram;
    uc_cpus_init cpus_init;
    uc_target_page_init target_page;
    uc_softfloat_initialize softfloat_initialize;
    uc_tcg_flush_tlb tcg_flush_tlb;
    uc_args_uc_t refresh_tlb_hooks;
    // Publishes again what translated code asks beside the CPU state.
    uc_args_uc_t publish_run;
    uc_fetch_again_t fetch_again;
    uc_invalidate_tb_t uc_invalidate_tb;
    void (*invalidate_trace)(struct uc_struct *uc, const struct hook *hook);
    void (*invalidate_exit)(struct uc_struct *uc, uint64_t exit_pc);
    uc_gen_tb_t uc_gen_tb;
    uc_tb_flush_t tb_flush;
    uc_add_inline_hook_t add_inline_hook;
    uc_del_inline_hook_t del_inline_hook;
    uc_pauth_sign_t pauth_sign;
    uc_pauth_strip_t pauth_strip;
    uc_pauth_auth_t pauth_auth;

    uc_context_size_t context_size;
    uc_context_save_t context_save;
    uc_context_restore_t context_restore;

    /*  only 1 cpu in unicorn,
        do not need current_cpu to handle current running cpu. */
    CPUState *cpu;

    uc_insn_hook_validate insn_hook_validate;
    uc_opcode_hook_validate_t opcode_hook_invalidate;

    MemoryRegion *system_memory;    // qemu/exec.c
    MemoryRegion *system_io;        // qemu/exec.c
    MemoryRegion io_mem_unassigned; // qemu/exec.c
    RAMList ram_list;               // qemu/exec.c
    /* qemu/exec.c */
    unsigned int alloc_hint;
    /* qemu/exec-vary.c */
    TargetPageBits *init_target_page;
    int target_bits; // User defined page bits by uc_ctl
    int cpu_model;
    BounceBuffer bounce;                // qemu/cpu-exec.c
    volatile sig_atomic_t exit_request; // qemu/cpu-exec.c
    /* qemu/accel/tcg/cpu-exec-common.c */
    /* always be true after call tcg_exec_init(). */
    bool tcg_allowed;
    /* This is a multi-level map on the virtual address space.
       The bottom level has pointers to PageDesc.  */
    void **l1_map; // qemu/accel/tcg/translate-all.c
    size_t l1_map_size;
    /* qemu/accel/tcg/translate-all.c */
    int v_l1_size;
    int v_l1_shift;
    int v_l2_levels;
    /* code generation context */
    TCGContext *tcg_ctx;
    /* memory.c */
    QTAILQ_HEAD(memory_listeners, MemoryListener) memory_listeners;
    QTAILQ_HEAD(, AddressSpace) address_spaces;
    /* The hook lists and the run-time fields after them keep their
     * offsets when a hook type is added: cold fields that came before the
     * lists moved to the end of the structure, hooks_to_del took their
     * place, and traced_runs fills padding at the end. */
    struct list hooks_to_del;

    // linked lists containing hooks per type
    struct list hook[UC_HOOK_MAX];
    int hooks_count[UC_HOOK_MAX];

    // hook to count number of instructions for uc_emu_start()
    uc_hook count_hook;

    size_t emu_counter; // current counter of uc_emu_start()
    size_t emu_count;   // save counter of uc_emu_start()

    /* Ordinary observed RAM checks these together. Recursion splits
     * accesses of at most eight bytes. */
    uint16_t size_recur_mem;
    uint16_t callbacks_added; /* An unwatched block may still be running. */

    /* What a callback can ask of the run, side by side for one load
     * (uc_requests). */
    bool stop_request;   // request to immediately stop emulation - for
                         // uc_emu_stop()
    bool quit_request;   // request to quit the current TB, but continue to
                         // emulate - for a new PC or changed code
    bool fetch_request;  // request to fetch the instruction again before it
                         // is executed - for uc_mem_protect() and the like
    bool timed_out;      // emulation timed out, that can retrieve via
                         // uc_query(UC_QUERY_TIMEOUT)
    bool init_tcg;       // already initialized local TCGv variables?
    bool emulation_done; // emulation is done by uc_emu_start()
    /* Bit i is set while hooks_count[i] is nonzero, so that the run paths
     * test several hook types at once. In padding: nothing else moves. */
    uint32_t hook_mask;
    void *run_timer;     // serves every timed run (uc.c)
    uint64_t timeout;    // timeout for uc_emu_start()

    uint64_t invalid_addr; // invalid address to be accessed
    int invalid_error;     // invalid memory code: 1 = READ, 2 = WRITE, 3 = CODE

    uint64_t traced_begin;
    /* The x86-64 emitter can test these adjacent fields in one load.
     * A level of one with both high fields zero is a plain outer run. */
    uint16_t nested_level;
    uint16_t use_exits;
    int active_hook_entries;
    uint64_t exits[UC_MAX_NESTED_LEVEL]; // When multiple exits is not enabled.
    GTree *ctl_exits; // addresses where emulation stops (@until param of
                      // uc_emu_start()) Also see UC_CTL_USE_EXITS for more
                      // details.

    int thumb; // thumb mode for ARM
    /* The IT state that register writes have given an ARM CPU since the last
     * write of the PC, or -1, and the one it had in front of them. */
    int it_state_written;
    int it_state_before;
    MemoryRegion **mapped_blocks;
    uint32_t mapped_block_count;
    uint32_t mapped_mmio_count;
    uint32_t mapped_block_cache_index;
    void *qemu_thread_data; // to support cross compile to Windows
                            // (qemu-thread-win32.c)
    uint32_t target_page_size;
    uint32_t target_page_align;
    uint64_t qemu_host_page_size;
    uint64_t qemu_real_host_page_size;
    int qemu_icache_linesize;
    /* ARCH_REGS_STORAGE_SIZE */
    uc_context_content context_content;
    int cpu_context_size;
    bool hook_insert; // insert new hook at begin of the hook list (append by
                      // default)
    bool scalar_entry; // One prefix attempt per eligible top-level x86 run.
    bool init_done;       // Whether the initialization is done.
    /* 32-bit or 64-bit x86 code: its blocks charge a counted run on their
     * own, and a short run may need no block at all. */
    bool block_budget;

    sigjmp_buf jmp_bufs[UC_MAX_NESTED_LEVEL]; // To support nested uc_emu_start

    FlatView *empty_view; // Static function variable moved from flatviews_init

    uint32_t tcg_buffer_size; // The buffer size we are going to use
#if defined(WIN32) && defined(WIN32_ENABLE_VEH)
    bool prealloc; // Commit the whole code gen buffer upfront instead of
                   // relying on lazy commit via the vectored exception handler.
                   // Avoids installing the process-global VEH, which is required
                   // for safe concurrent use of multiple uc instances. Only
                   // meaningful when the VEH path is compiled in; without it the
                   // buffer is always committed upfront.
    PVOID seh_handle;
    void *seh_closure;
#endif
    GArray *unmapped_regions;
    /* Counts the regions of memory that were taken away. The callback of a
     * device can do that in the middle of an access. */
    unsigned removed_regions;
    int32_t snapshot_level;
    GArray *snapshots; /* for each level up to that one the number of its
                          snapshot, a uint64_t */
    uint64_t last_snapshot;
    /* An engine that is opened later can get the memory of this one, but not
     * its number. */
    unsigned number;
    /* The memory map has changed since the last snapshot was saved or
     * restored. A store to a page that it holds changes it, too. */
    bool memory_changed;
    uint64_t nested; // the nested level of all exposed API
    bool thread_executable_entry;
    bool current_executable;
    bool skip_sync_pc_on_exit;
    /* The exit of the last top-level run, whose blocks stay cached: a
     * block translated for that exit ends at it or never reaches it, so
     * the next run with the same exit can use them all. */
    bool exit_kept;
    /* The same for the exits uc_ctl sets, which stay from run to run: the
     * blocks translated for them are good until the set changes. */
    bool ctl_exits_kept;
    unsigned traced_runs;
    uint64_t kept_exit;

    GHashTable *flat_views;
    bool memory_region_update_pending;
    uc_set_tlb_t set_tlb;

    /* A run that a callback started has ended. The callback goes on with the
     * state that run left, and the code around the callback gets its own
     * back when the callback returns: uc_callback_returns. */
    bool outer_moved;
    /* The callback has written what outer.block_state holds since that run
     * ended: ARM's CPSR, with the IT state and the instruction set. */
    bool outer_state_written;
    /* A callback or a nested run may have changed code. See uc_take_code. */
    bool code_taken;
    /* The first-pass interpreter runs an instruction: the CPU state is that
     * of the instruction during its accesses, which have no code address to
     * restore it from. */
    bool interpreting;
    struct uc_outer_code outer;
    /* The page a write to translated code's page last asked about, and
     * its descriptor, which lives until tb_cleanup. They stand at the end
     * for every field in front of them to keep its place. */
    uint64_t code_page_index;
    void *code_page_desc;
    /* Pairs of RAM blocks that share host storage. While there is none a
     * store changes code of its own mapping only. */
    unsigned host_alias_pairs;
    /* Counts the API calls that may change something: every call but the
     * ones that read registers, memory or a property (uc.c, UC_INIT). */
    uint32_t api_epoch;
    /* uc_ctl_flush_tb: the blocks are kept, and each is compared with the
     * code in memory before it runs again. The epoch grows with every such
     * flush and with every change of what a translator looks at beside the
     * code, the hooks and some of the CPU's state; the other two are its
     * values at the last one of each. */
    uint32_t tb_epoch;
    uint32_t tb_flush_epoch;
    uint32_t tb_state_epoch;
    uint32_t translator_state[10];
    /* The guest bytes that the blocks were made from, one block's behind the
     * other's, until a full flush. They are apart from the host code, whose
     * placement they would change otherwise. */
    uint8_t *tb_copies;
    size_t tb_copies_used;
    size_t tb_copies_size;
    uc_tb_flush_t tb_recheck;
    /* The end of the translated code when the innermost run began, if a
     * callback started it, else NULL. The runs around it are suspended in
     * blocks in front of it, which a full buffer must not take back. */
    void *nested_code;
    /* The innermost uc_ctl_request_cache that is making a block, or NULL. */
    struct uc_requested_fill *requested_fill;
    /* Whether the run a callback started last ran out of time. */
    bool nested_timed_out;
    /* Some blocks still assume that no hook or device can write flags
     * during an access or interrupt a helper. */
    bool unwatched_blocks;
    /* With quit_request and no change of PC, the end of the host code
     * for the instruction that is changing its own block. */
    uintptr_t smc_end;
};

/* Whether MR is RAM that a snapshot holds. Its bytes stay as they are: the
 * first store to one of its pages makes a copy, which takes the place of the
 * page in the map, and the store goes there. */
static inline bool uc_snapshot_holds(const struct uc_struct *uc,
                                     const MemoryRegion *mr)
{
    return mr->priority < uc->snapshot_level && mr->ram;
}

/* The epoch of a change that uc_ctl_flush_tb has to know of. The blocks keep
 * theirs in 32 bits. At the end of the range the epoch stays and every block
 * is older: each lookup compares it with memory again, until a flush between
 * two runs starts over. */
static inline uint32_t uc_next_epoch(struct uc_struct *uc)
{
    uc->tb_epoch += uc->tb_epoch != UINT32_MAX;
    return uc->tb_epoch;
}

/* The epoch that a block made or compared now remembers. */
static inline uint32_t uc_block_epoch(const struct uc_struct *uc)
{
    return uc->tb_epoch - (uc->tb_epoch == UINT32_MAX);
}

/* Drops the blocks kept for the last run's exit: before a run with another
 * exit, a nested run, or a translation outside any run. */
static inline void uc_drop_kept_exit(struct uc_struct *uc)
{
    if (uc->exit_kept) {
        uc->exit_kept = false;
        uc->invalidate_exit(uc, uc->kept_exit);
    }
}

/* Context register access casts the payload to its target CPU state.
 * Match the alignment of SIMD and floating-point register storage. */
#define UC_CONTEXT_ALIGNMENT 16

/* Where the CPU state begins in what the library allocates for an engine and
 * for a context: at a cache line. Left to malloc(), saving and restoring it
 * takes up to half as long again, and loops that wait for the registers of the
 * guest are up to a sixth slower. */
#define UC_CPU_STATE_ALIGNMENT 64

// Metadata stub for the variable-size cpu context used with uc_context_*()
struct uc_context {
    size_t context_size;  // size of the real internal context structure
    uc_mode mode;         // the mode of this context
    uc_arch arch;         // the arch of this context
    int snapshot_level;   // the memory snapshot level to restore
    int content;          // the UC_CTL_CONTEXT_* parts saved in this context
    FlatView *fv;         // The current flatview of the memory
    uint64_t snapshot;    // the number of the memory snapshot
    unsigned owner;       // and that of the engine that has it
    bool cleared;         // whether a save has cleared what it leaves out
    char unused[UC_CPU_STATE_ALIGNMENT - 2 * sizeof(void *) - 5 * sizeof(int) -
                sizeof(uint64_t) - sizeof(bool)];
    // The saved CPU state. Register readers treat this as the CPU's own state
    // type, whose 16-byte aligned fields an x86 compiler reads with aligned
    // vector operands, so the header must not leave it misaligned.
    QEMU_ALIGN(UC_CONTEXT_ALIGNMENT, char data[0]);
};

// We have to support 32bit system so we can't hold uint64_t on void*
static inline void uc_add_exit(uc_engine *uc, uint64_t addr)
{
    uint64_t *new_exit = g_malloc(sizeof(uint64_t));
    *new_exit = addr;
    g_tree_insert(uc->ctl_exits, (gpointer)new_exit, (gpointer)1);
}

/* Whether the run has executed as many instructions as it may. */
static inline bool uc_count_reached(const uc_engine *uc)
{
    return uc->emu_count && uc->emu_counter >= uc->emu_count;
}

/* Other targets retain their count hook contract. In particular, a MIPS
 * branch and its delay slot must complete together before stopping. */
static inline bool uc_use_bounded_step(const uc_engine *uc)
{
    if (uc->emu_count != 1) {
        return false;
    }
    switch (uc->arch) {
#define UC_COUNT_ONE_ARCH(Arch) case Arch:
#include "count_one_architectures.def"
#undef UC_COUNT_ONE_ARCH
        return true;
    default:
        return false;
    }
}

/* Both unobserved and instrumented x86 intervals may end at dispatch.
 * Do not embed a halt for a particular run's exit in a reusable block.
 * Observers of translation, block boundaries or fetches need the full
 * translation path, including when they are added by a callback. */
#define UC_HOOK_BIT(idx) (1u << UC_HOOK_##idx##_IDX)
#define UC_X86_TRACE_BLOCKERS                                                  \
    (UC_HOOK_BIT(BLOCK) | UC_HOOK_BIT(BLOCK_ICOUNT) | UC_HOOK_BIT(INSN) |       \
     UC_HOOK_BIT(EDGE_GENERATED) | UC_HOOK_BIT(TCG_OPCODE) |                   \
     UC_HOOK_BIT(TLB_FILL) | UC_HOOK_BIT(MEM_FETCH))

/* The hooks that are told of the address at which a run ends: that it is
 * looked up, fetched and translated, and of the edge that leads there. With
 * any others it is not fetched, as without hooks. */
#define UC_END_OBSERVERS                                                       \
    (UC_HOOK_BIT(EDGE_GENERATED) | UC_HOOK_BIT(TCG_OPCODE) |                   \
     UC_HOOK_BIT(TLB_FILL) | UC_HOOK_BIT(MEM_FETCH))

/* The hooks that are told of blocks, or of what is in them: for them a block
 * ends at each branch. */
#define UC_BLOCK_OBSERVERS                                                     \
    (UC_HOOK_BIT(CODE) | UC_HOOK_BIT(BLOCK) | UC_HOOK_BIT(BLOCK_ICOUNT) |      \
     UC_HOOK_BIT(EDGE_GENERATED) | UC_HOOK_BIT(TCG_OPCODE))

/* The hooks that are called for an access, in the middle of a block. */
#define UC_MEMORY_HOOKS                                                        \
    (UC_HOOK_BIT(MEM_READ) | UC_HOOK_BIT(MEM_WRITE) |                          \
     UC_HOOK_BIT(MEM_READ_AFTER) | UC_HOOK_BIT(MEM_WRITE_AFTER))

/* A successful access may call back without leaving the current block.
 * At epoch saturation new blocks cannot be ordered against new code
 * hooks. Translate them for callbacks until the next full recheck. */
static inline bool uc_has_memory_callbacks(const uc_engine *uc)
{
    return (uc->hook_mask & UC_MEMORY_HOOKS) || uc->mapped_mmio_count ||
           uc->tb_epoch == UINT32_MAX;
}

static inline bool uc_x86_trace_eligible(const uc_engine *uc)
{
    return uc->nested_level == 1 &&
           (uc->mode == UC_MODE_32 || uc->mode == UC_MODE_64) &&
           !uc->emu_count && !uc->count_hook && !uc->use_exits &&
           !(uc->hook_mask & UC_X86_TRACE_BLOCKERS);
}

// This function has to exist since we would like to accept uint32_t or
// it's complex to achieve so.
/* Out of line: the address of its local would make each caller check its
 * stack on every call, and the exit checks run at every block start. */
static QEMU_NOINLINE QEMU_UNUSED_FUNC int uc_exits_contain(uc_engine *uc,
                                                           uint64_t addr)
{
    return g_tree_lookup(uc->ctl_exits, (gpointer)(&addr)) == (gpointer)1;
}

static inline int uc_addr_is_exit(uc_engine *uc, uint64_t addr)
{
    if (uc->use_exits) {
        return uc_exits_contain(uc, addr);
    } else {
        /* Cache requests made outside a run have no active exit. */
        return uc->nested_level && uc->exits[uc->nested_level - 1] == addr;
    }
}

/*
 break translation loop:
 This is done in two cases:
 1. the user wants to stop the emulation.
 2. the user has set it IP. This requires to restart the internal
 CPU emulation and rebuild some translation blocks
*/
static inline uc_err break_translation_loop(uc_engine *uc)
{
    if (uc->emulation_done) {
        return UC_ERR_OK;
    }

    // TODO: make this atomic somehow?
    if (uc->cpu) {
        // exit the current TB
        cpu_exit(uc->cpu);
    }

    return UC_ERR_OK;
}

/* Recheck the instruction when its callback returns. Only the CPU
 * knows its address, and the callback can still restore the mapping.
 * Suspended runs do the same when their callbacks return. */
static inline void uc_take_code(uc_engine *uc)
{
    if (uc->nested_level) {
        uc->code_taken = true;
        uc->fetch_request = true;
        break_translation_loop(uc);
    }
}

/* The instruction a callback was called for, if the CPU is not there: a run
 * that the callback started has moved it. */
static inline const struct uc_outer_code *uc_outer_insn(const uc_engine *uc)
{
    return uc->outer_moved && !uc->skip_sync_pc_on_exit ? &uc->outer : NULL;
}

void uc_resume_outer(uc_engine *uc);

/* What callbacks have asked of the run, with one load. */
static inline uint32_t uc_requests(const uc_engine *uc)
{
    uint32_t requests;

    memcpy(&requests,
           (const char *)uc + offsetof(struct uc_struct, stop_request),
           sizeof(requests));
    return requests;
}

/* The same for the two that count between the hooks of an instruction. A
 * callback has often just asked for the stop, and a load of more than that
 * byte would wait until it is in the cache. */
static inline bool uc_stop_or_fetch(const uc_engine *uc)
{
    return uc->stop_request | uc->fetch_request;
}

/* The running instruction invalidated its block and has work left. A
 * redirect from a callback takes precedence over reaching the next PC. */
static inline bool uc_smc_pending(const uc_engine *uc)
{
    return uc->quit_request && !uc->skip_sync_pc_on_exit;
}

/* An explicit stop still applies at its ordinary interruption point. */
static inline bool uc_smc_waits(const uc_engine *uc)
{
    return uc_smc_pending(uc) && !uc->stop_request;
}

/* Whether the instruction is to be fetched again before the run goes on. It
 * is not where the run leaves it, for a stop or for a new PC. */
static inline bool uc_fetch_waits(const uc_engine *uc)
{
    return uc->fetch_request && !uc->stop_request && !uc->skip_sync_pc_on_exit;
}

/* Behind every callback, before anything else looks at the CPU state. The
 * JIT_CALLBACK_GUARD macros do it. For a call in generated code the exit
 * check behind the call does: the end of a nested run raises its flag. */
static inline void uc_callback_returns(uc_engine *uc)
{
    if (unlikely(uc->outer_moved)) {
        uc_resume_outer(uc);
    }
}

#ifdef UNICORN_TRACER
#define UC_TRACE_START(loc) trace_start(get_tracer(), loc)
#define UC_TRACE_END(loc, fmt, ...)                                            \
    trace_end(get_tracer(), loc, fmt, __VA_ARGS__)

typedef enum trace_loc {
    UC_TRACE_TB_EXEC = 0,
    UC_TRACE_TB_TRANS,
    UC_TRACER_MAX
} trace_loc;

typedef struct uc_tracer {
    int64_t starts[UC_TRACER_MAX];
} uc_tracer;

uc_tracer *get_tracer();

void trace_start(uc_tracer *tracer, trace_loc loc);

void trace_end(uc_tracer *tracer, trace_loc loc, const char *fmt, ...);

#else
#define UC_TRACE_START(loc)
#define UC_TRACE_END(loc, fmt, ...)
#endif

#endif
/* vim: set ts=4 noet:  */
