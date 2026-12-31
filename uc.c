/* Modified by NeverD contributors, 2026-12-31: live x86 registers. */
/* Modified by NeverD contributors, 2026-12-31: AArch64 register reads. */
/* Modified by NeverD contributors, 2026-12-31: checked x86 batches. */
/* Modified by NeverD contributors, 2026-12-31: reuse the first checked
 * interval of a host memory access. */
/* Modified by NeverD contributors, 2026-12-30: SPARC32 start address and
 * restoration of replaced memory mappings. */
/* Modified by NeverD contributors, 2026-12-29: preserve code changes across nested
 * runs and track new memory callbacks in a running block. Share requests
 * to refetch code. */
/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified by NeverD contributors, 2026-12-22: x86 execution, observers,
 * run timers, contexts and TriCore models.
 * Modified by NeverD contributors, 2026-12-23: register access in a context
 * says so to the targets; split MMIO regions keep their permissions;
 * snapshots: the mapped blocks sorted by where they
 * are mapped, a restore that frees the copies before it unmaps and maps the
 * region mapped first back, and regions mapped since a snapshot unmapped for
 * good.
 * Modified by NeverD contributors, 2026-12-24: a context restored from a
 * callback goes on from its PC, which leaves the block unless the callback
 * restores the address it runs for. The blocks kept for the exits uc_ctl
 * set go when that set changes.
 * Modified by NeverD contributors, 2026-12-25: the calls that may change
 * something are counted, and the hooks a translator looks at are told
 * apart, for uc_ctl_flush_tb; the end of a run in a callback leaves the
 * count, the stop and the timeout of the run around it alone.
 * Modified by NeverD contributors, 2026-12-26: a stop from another thread at
 * the beginning of a run is not lost; what a run writes before it begins. */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-27: AArch64 batch reads; the mode
 * that a target tells; contexts that do not fit the CPU, and where their data
 * lies; what a snapshot holds is asked in one place.
 * Modified by NeverD contributors, 2026-12-29: who asks for the copy of a
 * page; ends of a run that a callback sets; regions that are unmapped between
 * two snapshots; snapshots whose memory is gone; the state of the thread
 * behind each way out of a context; the block that a new edge comes from; a
 * hook of edges drops the blocks that go on behind a branch. */
/* Modified by NeverD contributors, 2026-12-30: retire cached mappings
 * when virtual TLB providers change. */
/* Modified by NeverD contributors, 2026-12-30: honor PC changes in the
 * successful prefix of a register batch. */
/* Modified by NeverD contributors, 2026-12-30: live AArch64 register writes. */
/* Modified by NeverD contributors, 2026-12-31: ARM register batches. */

#include "unicorn/unicorn.h"
#if defined(UNICORN_HAS_OSXKERNEL)
#include <libkern/libkern.h>
#else
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#endif

#include <time.h> // nanosleep
#include <string.h>
#ifndef _WIN32
#include <pthread.h>
#endif

#include "uc_priv.h"

// target specific headers
#include "qemu/target/m68k/unicorn.h"
#include "qemu/target/i386/unicorn.h"
#include "qemu/target/arm/unicorn.h"
#include "qemu/target/mips/unicorn.h"
#include "qemu/target/sparc/unicorn.h"
#include "qemu/target/ppc/unicorn.h"
#include "qemu/target/riscv/unicorn.h"
#include "qemu/target/s390x/unicorn.h"
#include "qemu/target/tricore/unicorn.h"

#include "qemu/include/tcg/tcg-apple-jit.h"
#include "qemu/include/qemu/queue.h"
#include "qemu-common.h"
#include "uc_trace.h"

static void clear_deleted_hooks(uc_engine *uc);
static uc_err uc_snapshot(uc_engine *uc);
static uc_err uc_restore_latest_snapshot(uc_engine *uc);

#if defined(__APPLE__) && defined(HAVE_PTHREAD_JIT_PROTECT) &&                 \
    (defined(__arm__) || defined(__aarch64__))
static void save_jit_state(uc_engine *uc)
{
    if (!uc->nested) {
        uc->thread_executable_entry = thread_executable();
        uc->current_executable = uc->thread_executable_entry;
    }

    uc->nested += 1;
}

static void restore_jit_state(uc_engine *uc)
{
    assert(uc->nested > 0);
    if (uc->nested == 1) {
        assert_executable(uc->current_executable);
        if (uc->current_executable != uc->thread_executable_entry) {
            if (uc->thread_executable_entry) {
                jit_write_protect(true);
            } else {
                jit_write_protect(false);
            }
        }
    }
    uc->nested -= 1;
}
#else
static void save_jit_state(uc_engine *uc)
{
    (void)uc;
}
static void restore_jit_state(uc_engine *uc)
{
    (void)uc;
}
#endif

static void *hook_insert(struct list *l, struct hook *h)
{
    void *item = list_insert(l, (void *)h);
    if (item) {
        h->refs++;
    }
    return item;
}

static void *hook_append(struct list *l, struct hook *h)
{
    void *item = list_append(l, (void *)h);
    if (item) {
        h->refs++;
    }
    return item;
}

static void hook_delete(void *data)
{
    struct hook *h = (struct hook *)data;

    h->refs--;

    if (h->refs == 0) {
        free(h);
    }
}

UNICORN_EXPORT
unsigned int uc_version(unsigned int *major, unsigned int *minor)
{
    if (major != NULL && minor != NULL) {
        *major = UC_API_MAJOR;
        *minor = UC_API_MINOR;
    }

    return (UC_API_MAJOR << 24) + (UC_API_MINOR << 16) + (UC_API_PATCH << 8) +
           UC_API_EXTRA;
}

static uc_err default_reg_read(void *env, int mode, unsigned int regid,
                               void *value, size_t *size)
{
    return UC_ERR_HANDLE;
}

static uc_err default_reg_write(void *env, int mode, unsigned int regid,
                                const void *value, size_t *size, int *setpc)
{
    return UC_ERR_HANDLE;
}

UNICORN_EXPORT
uc_err uc_errno(uc_engine *uc)
{
    return uc->errnum;
}

UNICORN_EXPORT
const char *uc_strerror(uc_err code)
{
    switch (code) {
    default:
        return "Unknown error code";
    case UC_ERR_OK:
        return "OK (UC_ERR_OK)";
    case UC_ERR_NOMEM:
        return "No memory available or memory not present (UC_ERR_NOMEM)";
    case UC_ERR_ARCH:
        return "Invalid/unsupported architecture (UC_ERR_ARCH)";
    case UC_ERR_HANDLE:
        return "Invalid handle (UC_ERR_HANDLE)";
    case UC_ERR_MODE:
        return "Invalid mode (UC_ERR_MODE)";
    case UC_ERR_VERSION:
        return "Different API version between core & binding (UC_ERR_VERSION)";
    case UC_ERR_READ_UNMAPPED:
        return "Invalid memory read (UC_ERR_READ_UNMAPPED)";
    case UC_ERR_WRITE_UNMAPPED:
        return "Invalid memory write (UC_ERR_WRITE_UNMAPPED)";
    case UC_ERR_FETCH_UNMAPPED:
        return "Invalid memory fetch (UC_ERR_FETCH_UNMAPPED)";
    case UC_ERR_HOOK:
        return "Invalid hook type (UC_ERR_HOOK)";
    case UC_ERR_INSN_INVALID:
        return "Invalid instruction (UC_ERR_INSN_INVALID)";
    case UC_ERR_MAP:
        return "Invalid memory mapping (UC_ERR_MAP)";
    case UC_ERR_WRITE_PROT:
        return "Write to write-protected memory (UC_ERR_WRITE_PROT)";
    case UC_ERR_READ_PROT:
        return "Read from non-readable memory (UC_ERR_READ_PROT)";
    case UC_ERR_FETCH_PROT:
        return "Fetch from non-executable memory (UC_ERR_FETCH_PROT)";
    case UC_ERR_ARG:
        return "Invalid argument (UC_ERR_ARG)";
    case UC_ERR_READ_UNALIGNED:
        return "Read from unaligned memory (UC_ERR_READ_UNALIGNED)";
    case UC_ERR_WRITE_UNALIGNED:
        return "Write to unaligned memory (UC_ERR_WRITE_UNALIGNED)";
    case UC_ERR_FETCH_UNALIGNED:
        return "Fetch from unaligned memory (UC_ERR_FETCH_UNALIGNED)";
    case UC_ERR_HOOK_EXIST:
        return "A hook for this event already exists (UC_ERR_HOOK_EXIST)";
    case UC_ERR_RESOURCE:
        return "Insufficient resource (UC_ERR_RESOURCE)";
    case UC_ERR_EXCEPTION:
        return "Unhandled CPU exception (UC_ERR_EXCEPTION)";
    case UC_ERR_OVERFLOW:
        return "Provided buffer is too small (UC_ERR_OVERFLOW)";
    case UC_ERR_MMU_READ:
        return "The tlb_fill hook returned false for a read (UC_ERR_MMU_READ)";
    case UC_ERR_MMU_WRITE:
        return "The tlb_fill hook returned false for a write (UC_ERR_MMU_WRITE)";
    case UC_ERR_MMU_FETCH:
        return "The tlb_fill hook returned false for a fetch (UC_ERR_MMU_FETCH)";
    }
}

UNICORN_EXPORT
bool uc_arch_supported(uc_arch arch)
{
    switch (arch) {
#ifdef UNICORN_HAS_ARM
    case UC_ARCH_ARM:
        return true;
#endif
#ifdef UNICORN_HAS_ARM64
    case UC_ARCH_ARM64:
        return true;
#endif
#ifdef UNICORN_HAS_M68K
    case UC_ARCH_M68K:
        return true;
#endif
#ifdef UNICORN_HAS_MIPS
    case UC_ARCH_MIPS:
        return true;
#endif
#ifdef UNICORN_HAS_PPC
    case UC_ARCH_PPC:
        return true;
#endif
#ifdef UNICORN_HAS_SPARC
    case UC_ARCH_SPARC:
        return true;
#endif
#ifdef UNICORN_HAS_X86
    case UC_ARCH_X86:
        return true;
#endif
#ifdef UNICORN_HAS_RISCV
    case UC_ARCH_RISCV:
        return true;
#endif
#ifdef UNICORN_HAS_S390X
    case UC_ARCH_S390X:
        return true;
#endif
#ifdef UNICORN_HAS_TRICORE
    case UC_ARCH_TRICORE:
        return true;
#endif
    /* Invalid or disabled arch */
    default:
        return false;
    }
}

/* What every API call starts with. A call that only reads uses this form:
 * it changes nothing a run was admitted with. */
#define UC_INIT_READ(uc)                                                       \
    save_jit_state(uc);                                                        \
    if (unlikely(!(uc)->init_done)) {                                          \
        int __init_ret = uc_init_engine(uc);                                   \
        if (unlikely(__init_ret != UC_ERR_OK)) {                               \
            return __init_ret;                                                 \
        }                                                                      \
    }

/* Every other call counts itself, whatever it goes on to do: a loop that
 * runs between callbacks asks the count whether a callback may have
 * changed hooks, registers, mappings or the way the run ends. */
#define UC_INIT(uc)                                                            \
    ++(uc)->api_epoch;                                                         \
    UC_INIT_READ(uc)

static gboolean uc_drop_exit_iter(gpointer key, gpointer val, gpointer data)
{
    uc_engine *uc = data;

    (void)val;
    uc->invalidate_exit(uc, *(uint64_t *)key);
    return false;
}

/* Drops the blocks that halt where a run ends, or pass it: in front of a change
 * of the exits that uc_ctl sets, of which some may have been kept for the next
 * run, and behind it. That is for a callback, whose run goes on with the
 * blocks that it has. */
static void uc_drop_exits(uc_engine *uc)
{
    if (!uc->use_exits) {
        for (int level = 0; level < uc->nested_level; level++) {
            uc->invalidate_exit(uc, uc->exits[level]);
        }
    } else if (uc->ctl_exits_kept || uc->nested_level) {
        g_tree_foreach(uc->ctl_exits, uc_drop_exit_iter, uc);
    }
    uc->ctl_exits_kept = false;
}

static gint uc_exits_cmp(gconstpointer a, gconstpointer b, gpointer user_data)
{
    uint64_t lhs = *((uint64_t *)a);
    uint64_t rhs = *((uint64_t *)b);

    if (lhs < rhs) {
        return -1;
    } else if (lhs == rhs) {
        return 0;
    } else {
        return 1;
    }
}

static uc_err uc_init_engine(uc_engine *uc)
{
    if (uc->init_done) {
        return UC_ERR_HANDLE;
    }

    uc->hooks_to_del.delete_fn = hook_delete;

    for (int i = 0; i < UC_HOOK_MAX; i++) {
        uc->hook[i].delete_fn = hook_delete;
    }

    uc->ctl_exits = g_tree_new_full(uc_exits_cmp, NULL, g_free, NULL);

    if (machine_initialize(uc)) {
        return UC_ERR_RESOURCE;
    }
    assert((uintptr_t)uc->cpu->env_ptr % UC_CPU_STATE_ALIGNMENT == 0);

    // init tlb function
    if (!uc->cpu->cc->tlb_fill) {
        uc->set_tlb(uc, UC_TLB_CPU);
    }

    // init fpu softfloat
    uc->softfloat_initialize();

    if (uc->reg_reset) {
        uc->reg_reset(uc);
    }

    uc->context_content = UC_CTL_CONTEXT_CPU;

    uc->unmapped_regions = g_array_new(false, false, sizeof(MemoryRegion *));
    uc->snapshots = g_array_new(false, false, sizeof(uint64_t));

    /* Another thread that sees this uses the CPU, to stop a run. */
    smp_wmb();
    uc->init_done = true;

    return UC_ERR_OK;
}

static unsigned engines_opened;

UNICORN_EXPORT
uc_err uc_open(uc_arch arch, uc_mode mode, uc_engine **result)
{
    struct uc_struct *uc;

    if (arch < UC_ARCH_MAX) {
        const size_t jumps = offsetof(struct uc_struct, jmp_bufs);
        const size_t after = jumps + sizeof(uc->jmp_bufs);

        /* Clear all but the jump buffers, five sixths of the structure,
         * which sigsetjmp fills before any jump to them. */
        uc = malloc(sizeof(*uc));
        if (!uc) {
            // memory insufficient
            return UC_ERR_NOMEM;
        }
        memset(uc, 0, jumps);
        memset((char *)uc + after, 0, sizeof(*uc) - after);

        /* qemu/exec.c: phys_map_node_reserve() */
        uc->alloc_hint = 16;
        uc->errnum = UC_ERR_OK;
        uc->arch = arch;
        uc->mode = mode;
        uc->number = atomic_inc_fetch(&engines_opened);
        uc->block_budget =
            arch == UC_ARCH_X86 && (mode == UC_MODE_32 || mode == UC_MODE_64);
        uc->reg_read = default_reg_read;
        uc->reg_write = default_reg_write;

        // uc->ram_list = { .blocks = QLIST_HEAD_INITIALIZER(ram_list.blocks) };
        QLIST_INIT(&uc->ram_list.blocks);

        QTAILQ_INIT(&uc->memory_listeners);

        QTAILQ_INIT(&uc->address_spaces);

        switch (arch) {
        default:
            break;
#ifdef UNICORN_HAS_M68K
        case UC_ARCH_M68K:
            if ((mode & ~UC_MODE_M68K_MASK) || !(mode & UC_MODE_BIG_ENDIAN)) {
                free(uc);
                return UC_ERR_MODE;
            }
            uc->init_arch = uc_init_m68k;
            break;
#endif
#ifdef UNICORN_HAS_X86
        case UC_ARCH_X86:
            if ((mode & ~UC_MODE_X86_MASK) || (mode & UC_MODE_BIG_ENDIAN) ||
                !(mode & (UC_MODE_16 | UC_MODE_32 | UC_MODE_64))) {
                free(uc);
                return UC_ERR_MODE;
            }
            uc->init_arch = uc_init_x86_64;
            break;
#endif
#ifdef UNICORN_HAS_ARM
        case UC_ARCH_ARM:
            if ((mode & ~UC_MODE_ARM_MASK)) {
                free(uc);
                return UC_ERR_MODE;
            }
            uc->init_arch = uc_init_arm;

            if (mode & UC_MODE_THUMB) {
                uc->thumb = 1;
            }
            break;
#endif
#ifdef UNICORN_HAS_ARM64
        case UC_ARCH_ARM64:
            if (mode & ~UC_MODE_ARM_MASK) {
                free(uc);
                return UC_ERR_MODE;
            }
            uc->init_arch = uc_init_aarch64;
            break;
#endif

#if defined(UNICORN_HAS_MIPS) || defined(UNICORN_HAS_MIPSEL) ||                \
    defined(UNICORN_HAS_MIPS64) || defined(UNICORN_HAS_MIPS64EL)
        case UC_ARCH_MIPS:
            if ((mode & ~UC_MODE_MIPS_MASK) ||
                !(mode & (UC_MODE_MIPS32 | UC_MODE_MIPS64))) {
                free(uc);
                return UC_ERR_MODE;
            }
            if (mode & UC_MODE_BIG_ENDIAN) {
#ifdef UNICORN_HAS_MIPS
                if (mode & UC_MODE_MIPS32) {
                    uc->init_arch = uc_init_mips;
                }
#endif
#ifdef UNICORN_HAS_MIPS64
                if (mode & UC_MODE_MIPS64) {
                    uc->init_arch = uc_init_mips64;
                }
#endif
            } else { // little endian
#ifdef UNICORN_HAS_MIPSEL
                if (mode & UC_MODE_MIPS32) {
                    uc->init_arch = uc_init_mipsel;
                }
#endif
#ifdef UNICORN_HAS_MIPS64EL
                if (mode & UC_MODE_MIPS64) {
                    uc->init_arch = uc_init_mips64el;
                }
#endif
            }
            break;
#endif

#ifdef UNICORN_HAS_SPARC
        case UC_ARCH_SPARC:
            if ((mode & ~UC_MODE_SPARC_MASK) || !(mode & UC_MODE_BIG_ENDIAN) ||
                !(mode & (UC_MODE_SPARC32 | UC_MODE_SPARC64))) {
                free(uc);
                return UC_ERR_MODE;
            }
            if (mode & UC_MODE_SPARC64) {
                uc->init_arch = uc_init_sparc64;
            } else {
                uc->init_arch = uc_init_sparc;
            }
            break;
#endif
#ifdef UNICORN_HAS_PPC
        case UC_ARCH_PPC:
            if ((mode & ~UC_MODE_PPC_MASK) || !(mode & UC_MODE_BIG_ENDIAN) ||
                !(mode & (UC_MODE_PPC32 | UC_MODE_PPC64))) {
                free(uc);
                return UC_ERR_MODE;
            }
            if (mode & UC_MODE_PPC64) {
                uc->init_arch = uc_init_ppc64;
            } else {
                uc->init_arch = uc_init_ppc;
            }
            break;
#endif
#ifdef UNICORN_HAS_RISCV
        case UC_ARCH_RISCV:
            if ((mode & ~UC_MODE_RISCV_MASK) ||
                !(mode & (UC_MODE_RISCV32 | UC_MODE_RISCV64))) {
                free(uc);
                return UC_ERR_MODE;
            }
            if (mode & UC_MODE_RISCV32) {
                uc->init_arch = uc_init_riscv32;
            } else if (mode & UC_MODE_RISCV64) {
                uc->init_arch = uc_init_riscv64;
            } else {
                free(uc);
                return UC_ERR_MODE;
            }
            break;
#endif
#ifdef UNICORN_HAS_S390X
        case UC_ARCH_S390X:
            if ((mode & ~UC_MODE_S390X_MASK) || !(mode & UC_MODE_BIG_ENDIAN)) {
                free(uc);
                return UC_ERR_MODE;
            }
            uc->init_arch = uc_init_s390x;
            break;
#endif
#ifdef UNICORN_HAS_TRICORE
        case UC_ARCH_TRICORE:
            if ((mode & ~UC_MODE_TRICORE_MASK)) {
                free(uc);
                return UC_ERR_MODE;
            }
            uc->init_arch = uc_init_tricore;
            break;
#endif
        }

        if (uc->init_arch == NULL) {
            free(uc);
            return UC_ERR_ARCH;
        }

        uc->init_done = false;
        uc->cpu_model = INT_MAX; // INT_MAX means the default cpu model.

        *result = uc;

        return UC_ERR_OK;
    } else {
        return UC_ERR_ARCH;
    }
}

static void close_emu_timer(uc_engine *uc);

UNICORN_EXPORT
uc_err uc_close(uc_engine *uc)
{
    int i;
    MemoryRegion *mr;

    close_emu_timer(uc);
    if (!uc->init_done) {
        free(uc);
        return UC_ERR_OK;
    }

    /* Release owns the live TB tables, code pages and SMC bitmaps.
     * Flushing here would reset and resize them just before freeing. */
    if (uc->release) {
        uc->release(uc->tcg_ctx);
    }
    g_free(uc->tcg_ctx);

    // Cleanup CPU.
    g_free(uc->cpu->cpu_ases);
    g_free(uc->cpu->thread);

    /* cpu */
    qemu_vfree(uc->cpu);

    /* The common release path already dropped the cached views and
     * mapped subregions. Release the roots and detached regions last. */
    mr = &uc->io_mem_unassigned;
    mr->destructor(mr);
    mr = uc->system_io;
    mr->destructor(mr);
    mr = uc->system_memory;
    mr->destructor(mr);
    g_free(uc->system_memory);
    g_free(uc->system_io);
    for (size_t i = 0; i < uc->unmapped_regions->len; i++) {
        mr = g_array_index(uc->unmapped_regions, MemoryRegion *, i);
        mr->destructor(mr);
        g_free(mr);
    }
    g_array_free(uc->unmapped_regions, true);
    g_array_free(uc->snapshots, true);

    // Thread relateds.
    if (uc->qemu_thread_data) {
        g_free(uc->qemu_thread_data);
    }

    /* free */
    g_free(uc->init_target_page);

    // Other auxilaries.
    g_free(uc->l1_map);

    if (uc->bounce.buffer) {
        qemu_vfree(uc->bounce.buffer);
    }

    // free hooks and hook lists
    clear_deleted_hooks(uc);

    for (i = 0; i < UC_HOOK_MAX; i++) {
        list_clear(&uc->hook[i]);
    }

    free(uc->mapped_blocks);
    free(uc->tb_copies);

    g_tree_destroy(uc->ctl_exits);

    // finally, free uc itself.
    memset(uc, 0, sizeof(*uc));
    free(uc);

    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_reg_read_batch(uc_engine *uc, int const *regs, void **vals, int count)
{
    UC_INIT_READ(uc);
#ifdef UNICORN_HAS_X86
    if (uc->arch == UC_ARCH_X86) {
        uc_err err = x86_read_batch(uc, regs, vals, count);
        restore_jit_state(uc);
        return err;
    }
#endif
#ifdef UNICORN_HAS_ARM64
    if (uc->arch == UC_ARCH_ARM64) {
        uc_err err = arm64_read_batch(uc, regs, vals, count);
        restore_jit_state(uc);
        return err;
    }
#endif
#ifdef UNICORN_HAS_ARM
    if (uc->arch == UC_ARCH_ARM) {
        uc_err err = arm_read_batch(uc, regs, vals, count);
        restore_jit_state(uc);
        return err;
    }
#endif
    reg_read_t reg_read = uc->reg_read;
    void *env = uc->cpu->env_ptr;
    int mode = uc->mode;
    int i;

    for (i = 0; i < count; i++) {
        unsigned int regid = regs[i];
        void *value = vals[i];
        size_t size = (size_t)-1;
        uc_err err = reg_read(env, mode, regid, value, &size);
        if (err) {
            restore_jit_state(uc);
            return err;
        }
    }

    restore_jit_state(uc);
    return UC_ERR_OK;
}

/* A callback can write a new PC while an instruction is in flight, as a
 * memory operation. Keep that PC when the run exits instead of the one
 * restored from the generated code, on every target and through every
 * register write API. */
static inline void request_pc_change(uc_engine *uc)
{
    uc->quit_request = true;
    uc->skip_sync_pc_on_exit = true;
    break_translation_loop(uc);
}

/* A failed batch keeps the writes before the first error, including a
 * new PC. Let the execution loop see that PC when the callback returns. */
static inline uc_err finish_batch_write(uc_engine *uc, int setpc, uc_err err)
{
    if (setpc) {
        request_pc_change(uc);
    }
    restore_jit_state(uc);
    return err;
}

UNICORN_EXPORT
uc_err uc_reg_write_batch(uc_engine *uc, int const *regs, void *const *vals,
                          int count)
{
    UC_INIT(uc);
    int setpc = 0;
    uc_err err = UC_ERR_OK;
#ifdef UNICORN_HAS_X86
    if (uc->arch == UC_ARCH_X86) {
        err = x86_write_batch(uc, regs, vals, count, &setpc);
        return finish_batch_write(uc, setpc, err);
    }
#endif
#ifdef UNICORN_HAS_ARM64
    if (uc->arch == UC_ARCH_ARM64) {
        err = arm64_write_batch(uc, regs, vals, count, &setpc);
        return finish_batch_write(uc, setpc, err);
    }
#endif
#ifdef UNICORN_HAS_ARM
    if (uc->arch == UC_ARCH_ARM) {
        err = arm_write_batch(uc, regs, vals, count, &setpc);
        return finish_batch_write(uc, setpc, err);
    }
#endif
    reg_write_t reg_write = uc->reg_write;
    void *env = uc->cpu->env_ptr;
    int mode = uc->mode;
    int i;

    for (i = 0; i < count; i++) {
        unsigned int regid = regs[i];
        const void *value = vals[i];
        size_t size = (size_t)-1;
        err = reg_write(env, mode, regid, value, &size, &setpc);
        if (err) {
            break;
        }
    }
    return finish_batch_write(uc, setpc, err);
}

UNICORN_EXPORT
uc_err uc_reg_read_batch2(uc_engine *uc, int const *regs, void *const *vals,
                          size_t *sizes, int count)
{
    UC_INIT_READ(uc);
#ifdef UNICORN_HAS_X86
    if (uc->arch == UC_ARCH_X86) {
        uc_err err;
        if (unlikely(count == 1)) {
            err = reg_read_x86_64(uc->cpu->env_ptr, uc->mode, *regs, *vals,
                                  sizes);
        } else {
            err = x86_read_batch2(uc, regs, vals, sizes, count);
        }
        restore_jit_state(uc);
        return err;
    }
#endif
#ifdef UNICORN_HAS_ARM64
    if (uc->arch == UC_ARCH_ARM64) {
        uc_err err;
        if (unlikely(count == 1)) {
            err = reg_read_aarch64(uc->cpu->env_ptr, uc->mode, *regs, *vals,
                                   sizes);
        } else {
            err = arm64_read_batch2(uc, regs, vals, sizes, count);
        }
        restore_jit_state(uc);
        return err;
    }
#endif
#ifdef UNICORN_HAS_ARM
    if (uc->arch == UC_ARCH_ARM) {
        uc_err err = arm_read_batch2(uc, regs, vals, sizes, count);
        restore_jit_state(uc);
        return err;
    }
#endif
    reg_read_t reg_read = uc->reg_read;
    void *env = uc->cpu->env_ptr;
    int mode = uc->mode;
    int i;

    for (i = 0; i < count; i++) {
        unsigned int regid = regs[i];
        void *value = vals[i];
        uc_err err = reg_read(env, mode, regid, value, sizes + i);
        if (err) {
            restore_jit_state(uc);
            return err;
        }
    }

    restore_jit_state(uc);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_reg_write_batch2(uc_engine *uc, int const *regs,
                           const void *const *vals, size_t *sizes, int count)
{
    UC_INIT(uc);
    reg_write_t reg_write = uc->reg_write;
    void *env = uc->cpu->env_ptr;
    int mode = uc->mode;
    int setpc = 0;
    uc_err err = UC_ERR_OK;
    int i;

#ifdef UNICORN_HAS_X86
    if (uc->arch == UC_ARCH_X86) {
        if (unlikely(count == 1)) {
            err = reg_write_x86_64(env, mode, *regs, *vals, sizes, &setpc);
        } else {
            err = x86_write_batch2(uc, regs, vals, sizes, count, &setpc);
        }
        return finish_batch_write(uc, setpc, err);
    }
#endif
#ifdef UNICORN_HAS_ARM64
    if (uc->arch == UC_ARCH_ARM64) {
        err = arm64_write_batch2(uc, regs, vals, sizes, count, &setpc);
        return finish_batch_write(uc, setpc, err);
    }
#endif
#ifdef UNICORN_HAS_ARM
    if (uc->arch == UC_ARCH_ARM) {
        err = arm_write_batch2(uc, regs, vals, sizes, count, &setpc);
        return finish_batch_write(uc, setpc, err);
    }
#endif
    for (i = 0; i < count; i++) {
        unsigned int regid = regs[i];
        const void *value = vals[i];
        err = reg_write(env, mode, regid, value, sizes + i, &setpc);
        if (err) {
            break;
        }
    }
    return finish_batch_write(uc, setpc, err);
}

/* Keep the addressable size argument off the stack of the direct register
 * paths. Other architectures retain the sized dispatch. */
static QEMU_NOINLINE uc_err
generic_read_reg(uc_engine *uc, int regid, void *value)
{
    size_t size = SIZE_MAX;
    return uc->reg_read(uc->cpu->env_ptr, uc->mode, regid, value, &size);
}

/* The first call already needs initialization and a register callback.
 * Use the sized API with no capacity limit, keeping the capacity
 * off the initialized path. Each call enters and leaves JIT state once. */
static QEMU_NOINLINE uc_err first_reg_read(uc_engine *uc, int regid,
                                           void *value)
{
    size_t size = SIZE_MAX;
    return uc_reg_read2(uc, regid, value, &size);
}

UNICORN_EXPORT
uc_err uc_reg_read(uc_engine *uc, int regid, void *value)
{
    if (unlikely(!uc->init_done)) {
        return first_reg_read(uc, regid, value);
    }
    UC_INIT_READ(uc);
    uc_err err;
#ifdef UNICORN_HAS_X86
    if (uc->arch == UC_ARCH_X86) {
        if (likely(x86_live_register(uc->cpu->env_ptr, uc->mode, regid, value,
                                     NULL, false))) {
            err = UC_ERR_OK;
        } else {
            err = x86_read_remaining(uc, regid, value);
        }
    } else
#endif
#ifdef UNICORN_HAS_ARM64
    if (uc->arch == UC_ARCH_ARM64) {
        err = arm64_read_reg(uc, regid, value);
    } else
#endif
    {
        err = generic_read_reg(uc, regid, value);
    }
    restore_jit_state(uc);
    return err;
}

#ifdef UNICORN_HAS_X86
static QEMU_NOINLINE uc_err write_x86_other(uc_engine *uc, int regid,
                                            const void *value)
{
    int setpc = 0;
    uc_err err = x86_write_remaining(uc, regid, value, &setpc);
    return finish_batch_write(uc, !err && setpc, err);
}
#endif

static QEMU_NOINLINE uc_err write_arch_reg(uc_engine *uc, int regid,
                                           const void *value)
{
    int setpc = 0;
    uc_err err;
#ifdef UNICORN_HAS_ARM64
    if (uc->arch == UC_ARCH_ARM64) {
        err = arm64_write_reg(uc, regid, value, &setpc);
    } else
#endif
    {
        size_t size = SIZE_MAX;
        err = uc->reg_write(uc->cpu->env_ptr, uc->mode, regid, value, &size,
                            &setpc);
    }
    return finish_batch_write(uc, !err && setpc, err);
}

static QEMU_NOINLINE uc_err first_reg_write(uc_engine *uc, int regid,
                                            const void *value)
{
    size_t size = SIZE_MAX;
    return uc_reg_write2(uc, regid, value, &size);
}

UNICORN_EXPORT
uc_err uc_reg_write(uc_engine *uc, int regid, const void *value)
{
    if (unlikely(!uc->init_done)) {
        return first_reg_write(uc, regid, value);
    }
    UC_INIT(uc);
#ifdef UNICORN_HAS_X86
    if (uc->arch == UC_ARCH_X86) {
        if (unlikely(!x86_live_register(uc->cpu->env_ptr, uc->mode, regid, NULL,
                                        value, true))) {
            return write_x86_other(uc, regid, value);
        }
        if (unlikely(x86_pc_register(regid))) {
            request_pc_change(uc);
        }
        restore_jit_state(uc);
        return UC_ERR_OK;
    }
#endif
    return write_arch_reg(uc, regid, value);
}

UNICORN_EXPORT
uc_err uc_reg_read2(uc_engine *uc, int regid, void *value, size_t *size)
{
    UC_INIT_READ(uc);
    uc_err err = uc->reg_read(uc->cpu->env_ptr, uc->mode, regid, value, size);
    restore_jit_state(uc);
    return err;
}

UNICORN_EXPORT
uc_err uc_reg_write2(uc_engine *uc, int regid, const void *value, size_t *size)
{
    UC_INIT(uc);
    int setpc = 0;
    uc_err err =
        uc->reg_write(uc->cpu->env_ptr, uc->mode, regid, value, size, &setpc);
    if (err) {
        restore_jit_state(uc);
        return err;
    }
    if (setpc) {
        request_pc_change(uc);
    }

    restore_jit_state(uc);
    return UC_ERR_OK;
}

static inline uint64_t memory_region_len(uc_engine *uc, MemoryRegion *mr,
                                         uint64_t address, uint64_t count)
{
    hwaddr end = mr->end;
    while (unlikely(mr->container != uc->system_memory)) {
        mr = mr->container;
        end += mr->addr;
    }
    return (uint64_t)MIN(count, end - address);
}

static inline MemoryRegion *mapped_interval(uc_engine *uc, uint64_t address,
                                            uint64_t size, uint64_t *len)
{
    MemoryRegion *mr = uc->memory_mapping(uc, address);

    if (mr) {
        *len = memory_region_len(uc, mr, address, size);
    }
    return mr;
}

/* Validate the part of an access beyond the first region. A device may
 * change the map while it runs, so look those regions up again when
 * actually transferring the bytes. */
static inline bool mapped_tail(uc_engine *uc, uint64_t address, uint64_t size)
{
    do {
        uint64_t len;

        if (!mapped_interval(uc, address, size, &len)) {
            return false;
        }
        address += len;
        size -= len;
    } while (size);
    return true;
}

/* Check the whole range before touching it. Keep the first interval for
 * the caller, including its length. Empty requests touch no mapping. */
static inline MemoryRegion *check_mem_area(uc_engine *uc, uint64_t address,
                                           uint64_t size, uint64_t *first_len)
{
    MemoryRegion *first;
    uint64_t len;

    if (!size || address + size - 1 < address) {
        return NULL;
    }
    first = mapped_interval(uc, address, size, &len);
    if (!first) {
        return NULL;
    }
    if (unlikely(size > len) && !mapped_tail(uc, address + len, size - len)) {
        return NULL;
    }
    if (first_len) {
        *first_len = len;
    }
    return first;
}

uc_err uc_vmem_translate(uc_engine *uc, uint64_t address, uc_prot prot,
                              uint64_t *paddress)
{
    UC_INIT(uc);

    if (!(UC_PROT_READ == prot || UC_PROT_WRITE == prot ||
          UC_PROT_EXEC == prot)) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    // The sparc mmu doesn't support probe mode
    if (uc->arch == UC_ARCH_SPARC && uc->cpu->cc->tlb_fill == uc->cpu->cc->tlb_fill_cpu) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    if (!uc->virtual_to_physical(uc, address, prot, paddress)) {
        restore_jit_state(uc);
        switch (prot) {
        case UC_PROT_READ:
            return UC_ERR_READ_PROT;
        case UC_PROT_WRITE:
            return UC_ERR_WRITE_PROT;
        case UC_PROT_EXEC:
            return UC_ERR_FETCH_PROT;
        default:
            return UC_ERR_ARG;
        }
    }

    restore_jit_state(uc);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_vmem_read(uc_engine *uc, uint64_t address, uc_prot prot,
                           void *_bytes, size_t size)
{
    size_t count = 0, len;
    uint8_t *bytes = _bytes;
    uint64_t align;
    uint64_t pagesize;

    UC_INIT(uc);

    // qemu cpu_physical_memory_rw() size is an int
    if (size > INT_MAX) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    // The sparc mmu doesn't support probe mode
    if (uc->arch == UC_ARCH_SPARC && uc->cpu->cc->tlb_fill == uc->cpu->cc->tlb_fill_cpu) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    if (!(UC_PROT_READ == prot || UC_PROT_WRITE == prot ||
          UC_PROT_EXEC == prot)) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    while (count < size) {
        align = uc->target_page_align;
        pagesize = uc->target_page_size;
        len = MIN(size - count, (address & ~align) + pagesize - address);
        if (!uc->read_mem_virtual(uc, address, prot, bytes, len)) {
            restore_jit_state(uc);
            return UC_ERR_READ_PROT;
        }
        bytes += len;
        address += len;
        count += len;
    }
    assert(count == size);
    restore_jit_state(uc);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_vmem_write(uc_engine *uc, uint64_t address, uc_prot prot,
                           const void *_bytes, size_t size)
{
    size_t count = 0, len;
    const uint8_t *bytes = _bytes;
    uint64_t align;
    uint64_t pagesize;
    uint64_t paddr = 0;

    UC_INIT(uc);

    // qemu cpu_physical_memory_rw() size is an int
    if (size > INT_MAX) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    // The sparc mmu doesn't support probe mode
    if (uc->arch == UC_ARCH_SPARC && uc->cpu->cc->tlb_fill == uc->cpu->cc->tlb_fill_cpu) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    if (!(UC_PROT_READ == prot || UC_PROT_WRITE == prot ||
          UC_PROT_EXEC == prot)) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    while (count < size) {
        align = uc->target_page_align;
        pagesize = uc->target_page_size;
        len = MIN(size - count, (address & ~align) + pagesize - address);
	if (uc_vmem_translate(uc, address, prot, &paddr) != UC_ERR_OK) {
            restore_jit_state(uc);
            return UC_ERR_WRITE_PROT;
	}
        if (uc_mem_write(uc, paddr, bytes, len) != UC_ERR_OK) {
            restore_jit_state(uc);
            return UC_ERR_WRITE_PROT;
        }
        bytes += len;
        address += len;
        count += len;
    }
    assert(count == size);
    restore_jit_state(uc);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_mem_read(uc_engine *uc, uint64_t address, void *_bytes, uint64_t size)
{
    uint8_t *bytes = _bytes;
    MemoryRegion *mr;
    uint64_t len;

    UC_INIT_READ(uc);
    mr = check_mem_area(uc, address, size, &len);
    while (mr) {
        if (mr->ram && mr->container == uc->system_memory &&
            !uc->snapshot_level) {
            memcpy(bytes, mr->ram_block->host + (address - mr->addr), len);
        } else if (!uc->read_mem(&uc->address_space_memory, address, bytes,
                                 len)) {
            break;
        }
        size -= len;
        if (!size) {
            break;
        }
        address += len;
        bytes += len;
        mr = mapped_interval(uc, address, size, &len);
    }
    restore_jit_state(uc);
    return size ? UC_ERR_READ_UNMAPPED : UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_mem_write(uc_engine *uc, uint64_t address, const void *_bytes,
                    uint64_t size)
{
    const uint8_t *bytes = _bytes;
    MemoryRegion *mr;
    uint64_t len;

    UC_INIT(uc);
    mr = check_mem_area(uc, address, size, &len);
    while (mr) {
        if (uc_snapshot_holds(uc, mr)) {
            uint64_t align = uc->target_page_align;
            mr = uc->memory_cow(uc, mr, address & ~align,
                                (len + (address & align) + align) & ~align, 0);
            if (!mr) {
                restore_jit_state(uc);
                return UC_ERR_NOMEM;
            }
        }
        if (!uc->write_mem(&uc->address_space_memory, mr, address, bytes,
                           len)) {
            break;
        }
        size -= len;
        if (!size) {
            break;
        }
        address += len;
        bytes += len;
        mr = mapped_interval(uc, address, size, &len);
    }
    restore_jit_state(uc);
    return size ? UC_ERR_WRITE_UNMAPPED : UC_ERR_OK;
}

/*
 * One thread per engine serves every timed run: it sleeps until the
 * deadline of the run in progress and then stops that run. A run with a
 * timeout thus neither creates nor joins a thread. A run clears its
 * deadline under the lock before it returns, and the thread stops a run
 * only under that lock, so it never stops a later run. A nested run gives
 * the outer run its deadline back.
 */
struct uc_run_timer {
#ifdef _WIN32
    SRWLOCK lock;
    CONDITION_VARIABLE wake;
#else
    pthread_mutex_t lock;
    pthread_cond_t wake;
#endif
    QemuThread thread;
    uc_engine *uc;
    int64_t deadline;      /* run_timer_clock() when the run times out, or 0 */
    int64_t waiting_until; /* when the thread wakes by itself, or 0 */
    unsigned forks;        /* run_timer_forks when the thread started */
    bool quit;
};

#ifdef _WIN32
/* Windows has no fork(). */
static const unsigned run_timer_forks = 0;

static void run_timer_init(struct uc_run_timer *t)
{
    InitializeSRWLock(&t->lock);
    InitializeConditionVariable(&t->wake);
}

static void run_timer_destroy(struct uc_run_timer *t)
{
}

static inline void run_timer_lock(struct uc_run_timer *t)
{
    AcquireSRWLockExclusive(&t->lock);
}

static inline void run_timer_unlock(struct uc_run_timer *t)
{
    ReleaseSRWLockExclusive(&t->lock);
}

static inline void run_timer_signal(struct uc_run_timer *t)
{
    WakeConditionVariable(&t->wake);
}

static void run_timer_wait(struct uc_run_timer *t)
{
    SleepConditionVariableSRW(&t->wake, &t->lock, INFINITE, 0);
}

/* The performance counter: monotonic, in nanoseconds. */
static int64_t run_timer_clock(void)
{
    return get_clock();
}

/* Waits for a signal or for NS nanoseconds, rounded up to the whole
 * milliseconds that Windows waits in. */
static void run_timer_wait_for(struct uc_run_timer *t, int64_t ns)
{
    SleepConditionVariableSRW(&t->wake, &t->lock,
                              (DWORD)((ns + SCALE_MS - 1) / SCALE_MS), 0);
}
#else
/* A forked child has no timer thread, and a lock that some thread of its
 * parent held stays locked in it. Count the children so that one starts
 * its own timer and never takes an inherited lock. */
static unsigned run_timer_forks;
static pthread_once_t run_timer_once = PTHREAD_ONCE_INIT;

static void run_timer_forked(void)
{
    run_timer_forks++;
}

static void run_timer_watch_forks(void)
{
    pthread_atfork(NULL, NULL, run_timer_forked);
}

static void run_timer_init(struct uc_run_timer *t)
{
#ifndef __APPLE__
    pthread_condattr_t attr;
#endif

    pthread_once(&run_timer_once, run_timer_watch_forks);
    pthread_mutex_init(&t->lock, NULL);
#ifdef __APPLE__
    pthread_cond_init(&t->wake, NULL);
#else
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&t->wake, &attr);
    pthread_condattr_destroy(&attr);
#endif
}

static void run_timer_destroy(struct uc_run_timer *t)
{
    pthread_cond_destroy(&t->wake);
    pthread_mutex_destroy(&t->lock);
}

static inline void run_timer_lock(struct uc_run_timer *t)
{
    pthread_mutex_lock(&t->lock);
}

static inline void run_timer_unlock(struct uc_run_timer *t)
{
    pthread_mutex_unlock(&t->lock);
}

static inline void run_timer_signal(struct uc_run_timer *t)
{
    pthread_cond_signal(&t->wake);
}

static void run_timer_wait(struct uc_run_timer *t)
{
    pthread_cond_wait(&t->wake, &t->lock);
}

static int64_t run_timer_clock(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * NANOSECONDS_PER_SECOND + ts.tv_nsec;
}

/* Waits for a signal or for NS nanoseconds, which end at waiting_until. */
static void run_timer_wait_for(struct uc_run_timer *t, int64_t ns)
{
    struct timespec ts;

#ifdef __APPLE__
    ts.tv_sec = ns / NANOSECONDS_PER_SECOND;
    ts.tv_nsec = ns % NANOSECONDS_PER_SECOND;
    pthread_cond_timedwait_relative_np(&t->wake, &t->lock, &ts);
#else
    ts.tv_sec = t->waiting_until / NANOSECONDS_PER_SECOND;
    ts.tv_nsec = t->waiting_until % NANOSECONDS_PER_SECOND;
    pthread_cond_timedwait(&t->wake, &t->lock, &ts);
#endif
}
#endif

/* The engine's timer if this process runs its thread. */
static struct uc_run_timer *live_run_timer(uc_engine *uc)
{
    struct uc_run_timer *t = uc->run_timer;

    return t && t->forks == run_timer_forks ? t : NULL;
}

/* Waits for a signal or until the deadline, a second at most, so that a
 * 32-bit time_t never overflows. */
static void run_timer_sleep(struct uc_run_timer *t, int64_t now)
{
    int64_t ns = t->deadline - now;

    if (ns > NANOSECONDS_PER_SECOND) {
        ns = NANOSECONDS_PER_SECOND;
    }
    t->waiting_until = now + ns;
    run_timer_wait_for(t, ns);
}

static void *run_timer_fn(void *arg)
{
    struct uc_run_timer *t = arg;
    uc_engine *uc = t->uc;

    run_timer_lock(t);
    while (!t->quit) {
        int64_t now;

        if (!t->deadline) {
            t->waiting_until = 0;
            run_timer_wait(t);
            continue;
        }
        now = run_timer_clock();
        if (now < t->deadline) {
            run_timer_sleep(t, now);
            continue;
        }
        t->deadline = 0;
        if (!uc->emulation_done) {
            uc->timed_out = true;
            uc_emu_stop(uc);
        }
    }
    run_timer_unlock(t);
    return NULL;
}

static struct uc_run_timer *start_run_timer(uc_engine *uc)
{
    struct uc_run_timer *t = g_new0(struct uc_run_timer, 1);

    run_timer_init(t);
    /* A timer inherited through fork has no thread; its lock may be held. */
    g_free(uc->run_timer);
    t->uc = uc;
    t->forks = run_timer_forks;
    uc->run_timer = t;
    qemu_thread_create(uc, &t->thread, "timeout", run_timer_fn, t,
                       QEMU_THREAD_JOINABLE);
    return t;
}

/* Sets the deadline, waking the thread only when it would wake later by
 * itself, so that back-to-back runs wake it about once per timeout. */
static void arm_emu_timer(uc_engine *uc, int64_t deadline)
{
    struct uc_run_timer *t = live_run_timer(uc);
    bool wake;

    if (unlikely(!t)) {
        t = start_run_timer(uc);
    }
    run_timer_lock(t);
    t->deadline = deadline;
    wake = !t->waiting_until || deadline < t->waiting_until;
    run_timer_unlock(t);
    if (wake) {
        run_timer_signal(t);
    }
}

/* Out of line like disable_emu_timer, so start_vm keeps a call. */
static QEMU_NOINLINE void enable_emu_timer(uc_engine *uc, uint64_t timeout)
{
    const int64_t now = run_timer_clock();

    uc->timeout = timeout;
    arm_emu_timer(uc, timeout < (uint64_t)(INT64_MAX - now)
                          ? now + (int64_t)timeout
                          : INT64_MAX);
}

/* Out of line: uc_emu_start keeps this cold path to a call. */
static QEMU_NOINLINE void disable_emu_timer(uc_engine *uc)
{
    struct uc_run_timer *t = live_run_timer(uc);

    if (t) {
        run_timer_lock(t);
        t->deadline = 0;
        run_timer_unlock(t);
    }
}

static inline void reset_run(uc_engine *uc)
{
    uc->emu_counter = 0;
    uc->invalid_error = UC_ERR_OK;
    uc->emulation_done = false;
    uc->size_recur_mem = 0;
    uc->fetch_request = false;
    uc->timed_out = false;
}

/* What a run in a callback uses as well: the run around it gets it back. */
struct suspended_run {
    size_t count;
    size_t counter;
    int size_recur_mem;
    uint64_t timeout;
    int64_t deadline;
    bool stop;
    bool timed_out;
    bool interpreting;
    uintptr_t smc_end;
    uint8_t insn_state;
    uint8_t helper_changed;
    uint32_t last_tb_offset;
};

/* Before a run in a callback. It has a timeout of its own if TIMED, and
 * else runs on the time of the runs around it. The thread of the timer sets
 * its two flags with the lock held. */
static void suspend_run(uc_engine *uc, struct suspended_run *run, bool timed)
{
    struct uc_run_timer *t = live_run_timer(uc);

    if (t) {
        run_timer_lock(t);
    }
    run->count = uc->emu_count;
    run->counter = uc->emu_counter;
    run->size_recur_mem = uc->size_recur_mem;
    run->timeout = uc->timeout;
    run->deadline = t ? t->deadline : 0;
    run->stop = uc->stop_request;
    if (run->stop) {
        uc->stop_request = false;
    }
    run->timed_out = uc->timed_out;
    run->interpreting = uc->interpreting;
    run->smc_end = uc_smc_pending(uc) ? uc->smc_end : 0;
    uc->interpreting = false;
    run->insn_state = uc->cpu->uc_insn_state;
    run->helper_changed = uc->cpu->uc_helper_changed;
    run->last_tb_offset = uc->cpu->last_tb_offset;
    uc->cpu->uc_insn_state = UC_INSN_STARTS_OVER;
    reset_run(uc);
    if (t) {
        if (timed) {
            t->deadline = 0;
        }
        run_timer_unlock(t);
    }
}

/* After it. A stop, a count or a timeout ends the run it is for and none
 * around that one. */
static void resume_run(uc_engine *uc, const struct suspended_run *run,
                       bool timed)
{
    struct uc_run_timer *t = live_run_timer(uc);

    if (t) {
        run_timer_lock(t);
    }
    uc->emu_count = run->count;
    uc->emu_counter = run->counter;
    uc->size_recur_mem = run->size_recur_mem;
    uc->interpreting = run->interpreting;
    uc->cpu->uc_insn_state = run->insn_state;
    uc->cpu->uc_helper_changed = run->helper_changed;
    uc->cpu->last_tb_offset = run->last_tb_offset;
    uc->nested_timed_out = uc->timed_out;
    if (timed) {
        uc->timeout = run->timeout;
        uc->timed_out = run->timed_out;
    }
    uc->stop_request = run->stop || uc->timed_out;
    if (t) {
        if (timed) {
            t->deadline = 0;
        }
        run_timer_unlock(t);
    }
    if (run->smc_end) {
        uc->smc_end = run->smc_end;
        uc->quit_request = true;
    }
    if (uc->stop_request || run->smc_end) {
        break_translation_loop(uc);
    }
    if (timed && run->deadline) {
        arm_emu_timer(uc, run->deadline);
    }
}

static void close_emu_timer(uc_engine *uc)
{
    struct uc_run_timer *t = live_run_timer(uc);

    if (t) {
        run_timer_lock(t);
        t->quit = true;
        run_timer_unlock(t);
        run_timer_signal(t);
        qemu_thread_join(&t->thread);
        run_timer_destroy(t);
    }
    g_free(uc->run_timer);
    uc->run_timer = NULL;
}

static void hook_count_cb(struct uc_struct *uc, uint64_t address, uint32_t size,
                          void *user_data)
{
    // count this instruction. ah ah ah.
    uc->emu_counter++;
    // printf(":: emu counter = %u, at %lx\n", uc->emu_counter, address);

    /* A run without a limit gets here when a callback started it: the hook
     * is that of a run around it. */
    if (uc->emu_count && uc->emu_counter > uc->emu_count) {
        // printf(":: emu counter = %u, stop emulation\n", uc->emu_counter);
        uc_emu_stop(uc);
    }
}

static void adjust_hook_entries(uc_engine *uc, int index, int delta)
{
    QEMU_BUILD_BUG_ON(UC_HOOK_MAX > 32);
    /* Existing entries can belong to a removed provider or cover an
     * address that a new provider translates differently. */
    if (index == UC_HOOK_TLB_FILL_IDX &&
        uc->cpu->cc->tlb_fill != uc->cpu->cc->tlb_fill_cpu) {
        uc->tcg_flush_tlb(uc);
    }
    uc->hooks_count[index] += delta;
    if (uc->hooks_count[index]) {
        uc->hook_mask |= 1u << index;
    } else {
        uc->hook_mask &= ~(1u << index);
    }
    uc->active_hook_entries += delta;
    if (uc->publish_run) {
        uc->publish_run(uc);
    }
}

static QEMU_NOINLINE void clear_deleted_hooks(uc_engine *uc)
{
    struct list_item *cur;
    struct hook *hook;
    int i;

    for (cur = uc->hooks_to_del.head;
         cur != NULL && (hook = (struct hook *)cur->data); cur = cur->next) {
        assert(hook->to_delete);
        for (i = 0; i < UC_HOOK_MAX; i++) {
            if (list_remove(&uc->hook[i], (void *)hook)) {
                break;
            }
        }
    }

    list_clear(&uc->hooks_to_del);
}

/* Give one-off traces a cheap first pass and amortize translation only
 * after repeated calls to the same interval. This is a scheduling hint,
 * never a cache key. Each translated entry still goes through tb_find. */
#define X86_TRACE_JIT_AFTER 64
static bool cold_x86_trace(uc_engine *uc, uint64_t begin, uint64_t until)
{
    if (uc->arch != UC_ARCH_X86 || !uc->active_hook_entries ||
        !uc_x86_trace_eligible(uc)) {
        return false;
    }
    if (uc->traced_begin != begin || uc->exits[0] != until) {
        uc->traced_begin = begin;
        uc->traced_runs = 0;
    }
    if (uc->traced_runs >= X86_TRACE_JIT_AFTER) {
        return false;
    }
    uc->traced_runs++;
    return true;
}

#ifdef UNICORN_HAS_X86
/* After its cold-trace phase, a repeated observed interval needs nothing
 * else from start_vm: cold_x86_trace would neither change state nor ask
 * for a scalar entry, and the caller has excluded count hooks, timeouts,
 * exit lists, snapshots and MMIO. Make the same assignments start_vm makes
 * for this run and resume the CPU. Kept out of line: uc_emu_start is on
 * the single-step path, which is sensitive to its size. */
static QEMU_NOINLINE QEMU_ALIGNED(64) bool
x86_observed_repeat(uc_engine *uc, uint64_t begin, uint64_t until, uint64_t pc)
{
    if (uc->nested_level != 1 || uc->traced_begin != begin ||
        uc->exits[0] != until || uc->traced_runs < X86_TRACE_JIT_AFTER) {
        return false;
    }
    uc->skip_sync_pc_on_exit = false;
    uc->emu_count = 0;
    uc->scalar_entry = false;
    uc->exits[0] = until;
    x86_observed_run(uc, pc);
    return true;
}
#endif

/* Keep VM setup, timer creation and callbacks off the resident step path. */
static QEMU_NOINLINE uc_err start_vm(uc_engine *uc, uint64_t begin,
                                     uint64_t until, uint64_t timeout,
                                     size_t count)
{
    uint32_t begin_pc32 = READ_DWORD(begin);
    /* No code runs yet that would have to be left for the new PC. In a
     * callback the timer of a run around this one looks at this. */
    uc->emulation_done = uc->nested_level == 1;
    switch (uc->arch) {
    default:
        break;
#ifdef UNICORN_HAS_M68K
    case UC_ARCH_M68K:
        uc_reg_write(uc, UC_M68K_REG_PC, &begin_pc32);
        break;
#endif
#ifdef UNICORN_HAS_X86
    case UC_ARCH_X86:
        /* At top level there is no running TB to interrupt. Nested starts
         * still need the PC-write side effects for the suspended caller. */
        if (uc->nested_level == 1 &&
            (uc->mode == UC_MODE_32 || uc->mode == UC_MODE_64)) {
            uc->set_pc(uc, uc->mode == UC_MODE_32 ? begin_pc32 : begin);
            break;
        }
        switch (uc->mode) {
        default:
            break;
        case UC_MODE_16: {
            uint16_t ip;
            uint16_t cs;

            uc_reg_read(uc, UC_X86_REG_CS, &cs);
            // compensate for later adding up IP & CS
            ip = begin - cs * 16;
            uc_reg_write(uc, UC_X86_REG_IP, &ip);
            break;
        }
        case UC_MODE_32:
            uc_reg_write(uc, UC_X86_REG_EIP, &begin_pc32);
            break;
        case UC_MODE_64:
            uc_reg_write(uc, UC_X86_REG_RIP, &begin);
            break;
        }
        break;
#endif
#ifdef UNICORN_HAS_ARM
    case UC_ARCH_ARM:
        uc_reg_write(uc, UC_ARM_REG_R15, &begin_pc32);
        break;
#endif
#ifdef UNICORN_HAS_ARM64
    case UC_ARCH_ARM64:
        uc_reg_write(uc, UC_ARM64_REG_PC, &begin);
        break;
#endif
#ifdef UNICORN_HAS_MIPS
    case UC_ARCH_MIPS:
        if (uc->mode & UC_MODE_MIPS64) {
            uc_reg_write(uc, UC_MIPS_REG_PC, &begin);
        } else {
            uc_reg_write(uc, UC_MIPS_REG_PC, &begin_pc32);
        }
        break;
#endif
#ifdef UNICORN_HAS_SPARC
    case UC_ARCH_SPARC:
        if (uc->mode & UC_MODE_SPARC64) {
            uc_reg_write(uc, UC_SPARC_REG_PC, &begin);
        } else {
            uc_reg_write(uc, UC_SPARC_REG_PC, &begin_pc32);
        }
        break;
#endif
#ifdef UNICORN_HAS_PPC
    case UC_ARCH_PPC:
        if (uc->mode & UC_MODE_PPC64) {
            uc_reg_write(uc, UC_PPC_REG_PC, &begin);
        } else {
            uc_reg_write(uc, UC_PPC_REG_PC, &begin_pc32);
        }
        break;
#endif
#ifdef UNICORN_HAS_RISCV
    case UC_ARCH_RISCV:
        /* RISC-V instructions are at least two-byte aligned. The PC write
         * below would refuse an odd address and leave the old PC. */
        if (begin & 1) {
            return UC_ERR_ARG;
        }
        if (uc->mode & UC_MODE_RISCV64) {
            uc_reg_write(uc, UC_RISCV_REG_PC, &begin);
        } else {
            uc_reg_write(uc, UC_RISCV_REG_PC, &begin_pc32);
        }
        break;
#endif
#ifdef UNICORN_HAS_S390X
    case UC_ARCH_S390X:
        uc_reg_write(uc, UC_S390X_REG_PC, &begin);
        break;
#endif
#ifdef UNICORN_HAS_TRICORE
    case UC_ARCH_TRICORE:
        uc_reg_write(uc, UC_TRICORE_REG_PC, &begin_pc32);
        break;
#endif
    }
    uc->emulation_done = false;
    uc->skip_sync_pc_on_exit = false;
    uc->outer_moved = false;

    uc->emu_count = count;
    // remove count hook if counting isn't necessary
    /* A run in a callback leaves it: a run around this one may count with
     * it, and the block that one goes on in must not be dropped. */
    if (count <= 0 && uc->count_hook != 0 && uc->nested_level == 1) {
        uc_hook_del(uc, uc->count_hook);
        uc->count_hook = 0;

        // In this case, we have to drop all translated blocks.
        uc->tb_flush(uc);
    }
    const bool block_budget = uc->block_budget;
    const bool unobserved = block_budget && uc->nested_level == 1 &&
                            !uc->active_hook_entries && !uc->mapped_mmio_count;
    uc->scalar_entry = (unobserved || cold_x86_trace(uc, begin, until)) &&
                       !uc->use_exits &&
                       !uc->snapshot_level && !uc->mapped_mmio_count;
    /* A counted x86 TB checks its own allowance, including on direct
     * and nested entries. No synthetic instruction observer is needed. */
    if (count > 0 && uc->count_hook == 0 && !block_budget) {
        uc_err err;
        // callback to count instructions must be run before everything else,
        // so instead of appending, we must insert the hook at the begin
        // of the hook list
        uc->hook_insert = 1;
        err = uc_hook_add(uc, &uc->count_hook, UC_HOOK_CODE, hook_count_cb,
                          NULL, 1, 0);
        // restore to append mode for uc_hook_add()
        uc->hook_insert = 0;
        if (err != UC_ERR_OK) {
            return err;
        }
    }

    // If UC_CTL_UC_USE_EXITS is set, then the @until param won't have any
    // effect, unless a callback of the run takes that back.
    uc->exits[uc->nested_level - 1] = until;

    if (timeout) {
        // microseconds -> nanoseconds; a larger timeout never expires
        enable_emu_timer(uc, timeout <= UINT64_MAX / 1000 ? timeout * 1000
                                                         : UINT64_MAX);
    }

    uc->vm_start(uc);
    return UC_ERR_OK;
}

static inline uc_err take_run_error(uc_engine *uc)
{
    uc_err err = uc->invalid_error;
    uc->invalid_error = UC_ERR_OK;
    return err;
}

/* In a callback, where the run around it goes on: at the address the
 * callback was called for, or at a PC that the callback has written. */
static struct uc_outer_code outer_code(uc_engine *uc)
{
    struct uc_outer_code outer;

    if (uc->outer_moved && !uc->skip_sync_pc_on_exit) {
        /* Another run the callback started has moved the PC. */
        return uc->outer;
    }
    outer.pc = uc->get_pc(uc);
    outer.new_pc = uc->skip_sync_pc_on_exit;
    uc->keep_block_state(uc, outer.block_state, false);
    return outer;
}

/* A callback that has started a run returns. The run around it goes on
 * where it was, unless the callback has written a PC since. */
void uc_resume_outer(uc_engine *uc)
{
    CPUState *cpu = uc->cpu;

    uc->outer_moved = false;
    if (uc->skip_sync_pc_on_exit) {
        return;
    }
    if (uc->outer_state_written) {
        uc->keep_block_state(uc, uc->outer.block_state, false);
    }
    uc->set_pc(uc, uc->outer.pc);
    uc->keep_block_state(uc, uc->outer.block_state, true);
    if (uc->outer.new_pc) {
        request_pc_change(uc);
        return;
    }
    /* Take the flag back that start_nested raised, and leave it to anyone
     * who has asked for a stop. */
    cpu->icount_decr_ptr->u16.high = 0;
    smp_mb();
    if (uc->stop_request || cpu->exit_request) {
        cpu->icount_decr_ptr->u16.high = -1;
    }
    if (uc->code_taken) {
        uc_take_code(uc);
    }
}

/* Only a callback can suspend another run. Keep the outer run's
 * instruction budget live across both normal and failed nested starts. */
static QEMU_NOINLINE uc_err start_nested(uc_engine *uc, uint64_t begin,
                                        uint64_t until, uint64_t timeout,
                                        size_t count)
{
    if (uc->nested_level >= UC_MAX_NESTED_LEVEL) {
        return UC_ERR_RESOURCE;
    }
    /* What a run of guest code changes counts as an API call does. */
    ++uc->api_epoch;
    struct suspended_run run;
    suspend_run(uc, &run, timeout != 0);
    if (!timeout && run.timed_out) {
        /* The time of a run around this one, which it would run on, is up. */
        uc->timed_out = true;
        resume_run(uc, &run, false);
        return UC_ERR_OK;
    }
    /* A run that begins at the instruction of the callback finds what is
     * pending there. */
    const struct uc_outer_code outer = outer_code(uc);
    uc->outer = outer;
    uc->outer_moved = true;
    ++uc->nested_level;
    uc_err err = start_vm(uc, begin, until, timeout, count);
    --uc->nested_level;
    uc->outer = outer;
    uc->outer_moved = true;
    uc->outer_state_written = false;
    /* What a callback asked for behind the last instruction, as one that maps
     * the address the run ended at, is not for the outer run. */
    uc->skip_sync_pc_on_exit = false;
    uc->quit_request = false;
    uc->fetch_request = false;
    uc->cpu->exit_request = 0;
    uc->cpu->icount_decr_ptr->u16.high = -1;
    /* The outer run resumes inside a callback with its own exit. */
    if (uc->publish_run) {
        uc->publish_run(uc);
    }
    resume_run(uc, &run, timeout != 0);
    return err ? err : take_run_error(uc);
}

/* Aligned like the x86 step entries it calls: a step is timed per call. */
UNICORN_EXPORT
QEMU_ALIGNED(64) uc_err uc_emu_start(uc_engine *uc, uint64_t begin,
                                     uint64_t until, uint64_t timeout,
                                     size_t count)
{
    if (unlikely(uc->nested_level)) {
        return start_nested(uc, begin, until, timeout, count);
    }
    UC_INIT(uc);
    /* Fields that lie side by side, for one store each. A stop from another
     * thread is for this run from here on. */
    reset_run(uc);
    uc->stop_request = false;
    uc->quit_request = false;
    uc->nested_level = 1;
    uc->outer_moved = false;
    uc->outer_state_written = false;
    uc->code_taken = false;
    uc->interpreting = false;
    uc_err err = UC_ERR_OK;

#ifdef UNICORN_HAS_X86
    bool resident = false;
    if (!timeout && uc->block_budget &&
        !(uc->use_exits | uc->snapshot_level | uc->mapped_mmio_count)) {
        uint64_t pc = uc->mode == UC_MODE_32 ? READ_DWORD(begin) : begin;
        if (!uc->active_hook_entries) {
            resident = x86_resident_scalar(uc, pc, until, count);
            if (resident) {
                uc->emu_count = count;
                uc->exits[0] = until;
            }
        } else if (count == 1) {
            /* The callback path publishes the count and PC before
             * calling any observers, and gives a memory step an exception
             * target. */
            resident = x86_observed_step(uc, pc, until);
        } else if (!count) {
            resident = x86_observed_repeat(uc, begin, until, pc);
        }
    }
    if (!resident)
#endif
    {
        err = start_vm(uc, begin, until, timeout, count);
    }

    uc->nested_level = 0;
    uc->callbacks_added = false;
    uc->emulation_done = true;
    if (uc->hooks_to_del.head) {
        clear_deleted_hooks(uc);
    }
    restore_jit_state(uc);
    if (timeout && err == UC_ERR_OK) {
        disable_emu_timer(uc);
    }
    return err ? err : take_run_error(uc);
}

UNICORN_EXPORT
uc_err uc_emu_stop(uc_engine *uc)
{
    /* Any thread can call this, and does not see at once that a run begins
     * or ends: it raises the flag in any case, behind the request. A run
     * that puts the flag down looks at the request afterwards. api_epoch is
     * not for other threads to count. */
    uc->stop_request = true;
    smp_wmb();
    if (uc->init_done) {
        /* What uc_init_engine wrote before it is read after it. */
        smp_rmb();
        cpu_exit(uc->cpu);
    }
    return UC_ERR_OK;
}

// return target index where a memory region at the address exists, or could be
// inserted
//
// address either is inside the mapping at the returned index, or is in free
// space before the next mapping.
//
// if there is overlap, between regions, ending address will be higher than the
// starting address of the mapping at returned index
/* A block that a snapshot made copy-on-write lies in a container at its
 * address, and its own addr and end are then offsets in that container. The
 * mapped blocks stay sorted by where they are mapped. */
static uint64_t mapped_block_begin(const MemoryRegion *mr)
{
    const MemoryRegion *container = mr->container;

    if (container && container != mr->uc->system_memory) {
        return container->addr + mr->addr;
    }
    return mr->addr;
}

/* one past the last address */
static uint64_t mapped_block_end(const MemoryRegion *mr)
{
    return mapped_block_begin(mr) + (mr->end - mr->addr);
}

static int bsearch_mapped_blocks(const uc_engine *uc, uint64_t address)
{
    int left, right, mid;
    MemoryRegion *mapping;

    left = 0;
    right = uc->mapped_block_count;

    while (left < right) {
        mid = left + (right - left) / 2;

        mapping = uc->mapped_blocks[mid];

        if (mapped_block_end(mapping) - 1 < address) {
            left = mid + 1;
        } else if (mapped_block_begin(mapping) > address) {
            right = mid;
        } else {
            return mid;
        }
    }

    return left;
}

// find if a memory range overlaps with existing mapped regions
static bool memory_overlap(struct uc_struct *uc, uint64_t begin, size_t size)
{
    unsigned int i;
    uint64_t end = begin + size - 1;

    i = bsearch_mapped_blocks(uc, begin);

    // is this the highest region with no possible overlap?
    if (i >= uc->mapped_block_count)
        return false;

    // end address overlaps this region?
    if (end >= mapped_block_begin(uc->mapped_blocks[i]))
        return true;

    // not found

    return false;
}

static bool reserve_mapped_blocks(uc_engine *uc, unsigned extra)
{
    uint64_t count = uc->mapped_block_count;
    uint64_t cap = QEMU_ALIGN_UP(count, MEM_BLOCK_INCR);
    MemoryRegion **regions;

    if (count + extra <= cap) {
        return true;
    }
    cap = QEMU_ALIGN_UP(count + extra, MEM_BLOCK_INCR);
    if (cap > UINT32_MAX || cap > SIZE_MAX / sizeof(*regions)) {
        return false;
    }
    regions = g_realloc(uc->mapped_blocks, cap * sizeof(*regions));
    if (!regions) {
        return false;
    }
    uc->mapped_blocks = regions;
    return true;
}

/* The first memory hook or device invalidates code made on the assumption
 * that no callback can run during a successful access. */
static void drop_unwatched_blocks(uc_engine *uc)
{
    const struct hook everywhere = {.begin = 1};

    if (uc->unwatched_blocks) {
        uc->unwatched_blocks = false;
        uc->callbacks_added = uc->nested_level != 0;
        uc->invalidate_trace(uc, &everywhere);
    }
}

// common setup/error checking shared between uc_mem_map and uc_mem_map_ptr
static uc_err mem_map(uc_engine *uc, MemoryRegion *block)
{
    int pos;

    if (!block || !reserve_mapped_blocks(uc, 1)) {
        return UC_ERR_NOMEM;
    }

    pos = bsearch_mapped_blocks(uc, mapped_block_begin(block));

    // shift the array right to give space for the new pointer
    memmove(&uc->mapped_blocks[pos + 1], &uc->mapped_blocks[pos],
            sizeof(MemoryRegion *) * (uc->mapped_block_count - pos));

    uc->mapped_blocks[pos] = block;
    uc->mapped_block_count++;
    if (!block->ram) {
        uc->mapped_mmio_count++;
        drop_unwatched_blocks(uc);
    }

    return UC_ERR_OK;
}

static uc_err mem_map_check(uc_engine *uc, uint64_t address, uint64_t size,
                            uint32_t perms)
{
    if (size == 0) {
        // invalid memory mapping
        return UC_ERR_ARG;
    }

    // address cannot wrap around
    if (address + size - 1 < address) {
        return UC_ERR_ARG;
    }

    // address must be aligned to uc->target_page_size
    if ((address & uc->target_page_align) != 0) {
        return UC_ERR_ARG;
    }

    // size must be multiple of uc->target_page_size
    if ((size & uc->target_page_align) != 0) {
        return UC_ERR_ARG;
    }

    // check for only valid permissions
    if ((perms & ~UC_PROT_ALL) != 0) {
        return UC_ERR_ARG;
    }

    /* The backing allocator and slice descriptors use host sizes. */
    if (size > SIZE_MAX) {
        return UC_ERR_NOMEM;
    }

    // this area overlaps existing mapped regions?
    if (memory_overlap(uc, address, size)) {
        return UC_ERR_MAP;
    }

    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_mem_map(uc_engine *uc, uint64_t address, uint64_t size,
                  uint32_t perms)
{
    uc_err res;

    UC_INIT(uc);

    res = mem_map_check(uc, address, size, perms);
    if (res) {
        restore_jit_state(uc);
        return res;
    }

    res = mem_map(uc, uc->memory_map(uc, address, size, perms));
    restore_jit_state(uc);
    return res;
}

UNICORN_EXPORT
uc_err uc_mem_map_ptr(uc_engine *uc, uint64_t address, uint64_t size,
                      uint32_t perms, void *ptr)
{
    uc_err res;

    UC_INIT(uc);

    if (ptr == NULL) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    res = mem_map_check(uc, address, size, perms);
    if (res) {
        restore_jit_state(uc);
        return res;
    }

    res = mem_map(uc, uc->memory_map_ptr(uc, address, size, perms, ptr));
    restore_jit_state(uc);
    return res;
}

UNICORN_EXPORT
uc_err uc_mmio_map(uc_engine *uc, uint64_t address, uint64_t size,
                   uc_cb_mmio_read_t read_cb, void *user_data_read,
                   uc_cb_mmio_write_t write_cb, void *user_data_write)
{
    uc_err res;

    UC_INIT(uc);

    res = mem_map_check(uc, address, size, UC_PROT_ALL);
    if (res) {
        restore_jit_state(uc);
        return res;
    }

    // The callbacks do not need to be checked for NULL here, as their presence
    // (or lack thereof) will determine the permissions used.
    res = mem_map(uc, uc->memory_map_io(uc, address, size, read_cb, write_cb,
                                        user_data_read, user_data_write));
    restore_jit_state(uc);
    return res;
}

/*
    This function is similar to split_region, but for MMIO memory.

    Note this function may be called recursively.
*/
/* A piece of a split MMIO region keeps the region's permissions. As in
 * upstream Unicorn, whose tests require it, its callbacks see offsets from
 * the piece's own start. */
static bool remap_mmio_piece(struct uc_struct *uc, const mmio_cbs *cbs,
                             uint32_t perms, uint64_t start, uint64_t size)
{
    MemoryRegion *piece;

    if (uc_mmio_map(uc, start, size, cbs->read, cbs->user_data_read,
                    cbs->write, cbs->user_data_write) != UC_ERR_OK) {
        return false;
    }
    piece = uc->memory_mapping(uc, start);
    if (!piece) {
        return false;
    }
    piece->perms = perms;
    return true;
}

static bool split_mmio_region(struct uc_struct *uc, MemoryRegion *mr,
                              uint64_t address, uint64_t size, bool do_delete)
{
    uint64_t begin, end, chunk_end;
    uint64_t l_size, r_size, m_size;
    mmio_cbs backup;
    uint32_t perms;

    chunk_end = address + size;

    // This branch also break recursion.
    if (address <= mr->addr && chunk_end >= mr->end) {
        return true;
    }

    if (size == 0) {
        return false;
    }

    begin = mr->addr;
    end = mr->end;

    memcpy(&backup, mr->opaque, sizeof(mmio_cbs));
    perms = mr->perms;

    /* overlapping cases
     *               |------mr------|
     * case 1    |---size--|            // Is it possible???
     * case 2           |--size--|
     * case 3                  |---size--|
     */

    // unmap this region first, then do split it later
    if (uc_mem_unmap(uc, mr->addr, (uint64_t)int128_get64(mr->size)) !=
        UC_ERR_OK) {
        return false;
    }

    // adjust some things
    if (address < begin) {
        address = begin;
    }
    if (chunk_end > end) {
        chunk_end = end;
    }

    // compute sub region sizes
    l_size = (uint64_t)(address - begin);
    r_size = (uint64_t)(end - chunk_end);
    m_size = (uint64_t)(chunk_end - address);

    if (l_size > 0 && !remap_mmio_piece(uc, &backup, perms, begin, l_size)) {
        return false;
    }

    if (m_size > 0 && !do_delete &&
        !remap_mmio_piece(uc, &backup, perms, address, m_size)) {
        return false;
    }

    if (r_size > 0 &&
        !remap_mmio_piece(uc, &backup, perms, chunk_end, r_size)) {
        return false;
    }

    return true;
}

/* The caller has clipped the range to one mapped region. At most a
 * prefix, the protected middle and a suffix survive. Use relative lengths
 * so the final guest page can end exactly at 2^64. */
static bool split_region(uc_engine *uc, MemoryRegion *mr, uint64_t address,
                         uint64_t size, bool do_delete)
{
    struct uc_ram_slice parts[3] = {0};
    uint64_t total = int128_get64(mr->size);
    uint64_t left = address - mr->addr;
    unsigned n = 0;
    int pos;

    if (!size || (!left && size == total)) {
        return true;
    }
    if (left >= total || size > total - left) {
        return false;
    }
    if (left) {
        parts[n++].size = left;
    }
    if (!do_delete) {
        parts[n].offset = left;
        parts[n++].size = size;
    }
    if (size < total - left) {
        parts[n].offset = left + size;
        parts[n++].size = total - left - size;
    }

    pos = bsearch_mapped_blocks(uc, mapped_block_begin(mr));
    if ((unsigned)pos >= uc->mapped_block_count || uc->mapped_blocks[pos] != mr ||
        !reserve_mapped_blocks(uc, n - 1) || !uc->split_ram(mr, parts, n)) {
        return false;
    }
    memmove(uc->mapped_blocks + pos + n, uc->mapped_blocks + pos + 1,
            (uc->mapped_block_count - pos - 1) * sizeof(*uc->mapped_blocks));
    for (unsigned i = 0; i < n; ++i) {
        uc->mapped_blocks[pos + i] = parts[i].region;
    }
    uc->mapped_block_count += n - 1;
    return true;
}

UNICORN_EXPORT
uc_err uc_mem_protect(struct uc_struct *uc, uint64_t address, uint64_t size,
                      uint32_t perms)
{
    MemoryRegion *mr;
    uint64_t addr = address;
    uint64_t count, len;
    bool remove_exec = false;
    bool permissions_changed = false;
    uc_err err = UC_ERR_OK;

    UC_INIT(uc);

    // snapshot and protection can't be mixed
    if (uc->snapshot_level > 0) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    if (size == 0) {
        // trivial case, no change
        restore_jit_state(uc);
        return UC_ERR_OK;
    }

    // address must be aligned to uc->target_page_size
    if ((address & uc->target_page_align) != 0) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    // size must be multiple of uc->target_page_size
    if ((size & uc->target_page_align) != 0) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    // check for only valid permissions
    if ((perms & ~UC_PROT_ALL) != 0) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    // check that user's entire requested block is mapped
    // TODO check if protected is possible
    // deny after cow
    if (!check_mem_area(uc, address, size, NULL)) {
        restore_jit_state(uc);
        return UC_ERR_NOMEM;
    }

    // Now we know entire region is mapped, so change permissions
    // We may need to split regions if this area spans adjacent regions
    addr = address;
    count = 0;
    while (count < size) {
        mr = uc->memory_mapping(uc, addr);
        len = memory_region_len(uc, mr, addr, size - count);
        if (mr->ram) {
            if (!split_region(uc, mr, addr, len, false)) {
                err = UC_ERR_NOMEM;
                break;
            }

            mr = uc->memory_mapping(uc, addr);
            // will this remove EXEC permission?
            if (((mr->perms & UC_PROT_EXEC) != 0) &&
                ((perms & UC_PROT_EXEC) == 0)) {
                remove_exec = true;
            }
            if (mr->perms != perms) {
                permissions_changed = true;
            }
            uc->protect_ram(mr, perms);

        } else {
            if (!split_mmio_region(uc, mr, addr, len, false)) {
                err = UC_ERR_NOMEM;
                break;
            }

            mr = uc->memory_mapping(uc, addr);
            if (mr->perms != perms) {
                permissions_changed = true;
            }
            mr->perms = perms;
        }

        count += len;
        addr += len;
    }

    if (remove_exec) {
        uc_take_code(uc);
    }

    /* TLB entries cache the fast-path read/write/execute permissions.  Flush
     * after every real permission transition, including transitions where the
     * QEMU readonly bit itself did not change. */
    if (permissions_changed) {
        uc->tcg_flush_tlb(uc);
    }

    restore_jit_state(uc);
    return err;
}

static uc_err uc_mem_unmap_snapshot(struct uc_struct *uc, uint64_t address,
                                    uint64_t size, MemoryRegion **ret)
{
    MemoryRegion *mr;

    mr = uc->memory_mapping(uc, address);
    while (mr->container != uc->system_memory) {
        mr = mr->container;
    }

    if (mr->addr != address || int128_get64(mr->size) != size) {
        return UC_ERR_ARG;
    }

    /* A region mapped since the snapshot is one a restore removes. Moved out
     * as an older one is, a restore brought it back, over whatever had
     * taken its place: it goes now. */
    if (mr->priority >= uc->snapshot_level) {
        if (ret) {
            *ret = NULL;
        }
        uc->memory_unmap(uc, mr);
        return UC_ERR_OK;
    }

    if (ret) {
        *ret = mr;
    }

    uc->memory_moveout(uc, mr);

    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_mem_unmap(struct uc_struct *uc, uint64_t address, uint64_t size)
{
    MemoryRegion *mr;
    uint64_t addr;
    uint64_t count, len;
    uc_err err = UC_ERR_OK;

    UC_INIT(uc);

    if (size == 0) {
        // nothing to unmap
        restore_jit_state(uc);
        return UC_ERR_OK;
    }

    // address must be aligned to uc->target_page_size
    if ((address & uc->target_page_align) != 0) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    // size must be multiple of uc->target_page_size
    if ((size & uc->target_page_align) != 0) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }

    // check that user's entire requested block is mapped
    if (!check_mem_area(uc, address, size, NULL)) {
        restore_jit_state(uc);
        return UC_ERR_NOMEM;
    }

    if (uc->snapshot_level > 0) {
        uc_err res = uc_mem_unmap_snapshot(uc, address, size, NULL);
        uc_take_code(uc);
        restore_jit_state(uc);
        return res;
    }

    // Now we know entire region is mapped, so do the unmap
    // We may need to split regions if this area spans adjacent regions
    addr = address;
    count = 0;
    while (count < size) {
        mr = uc->memory_mapping(uc, addr);
        len = memory_region_len(uc, mr, addr, size - count);
        if (!mr->ram) {
            if (!split_mmio_region(uc, mr, addr, len, true)) {
                err = UC_ERR_NOMEM;
                break;
            }
        } else {
            if (!split_region(uc, mr, addr, len, true)) {
                err = UC_ERR_NOMEM;
                break;
            }
        }

        // if we can retrieve the mapping, then no splitting took place
        // so unmap here
        mr = uc->memory_mapping(uc, addr);
        if (mr != NULL) {
            uc->memory_unmap(uc, mr);
        }
        count += len;
        addr += len;
    }
    uc_take_code(uc);

    restore_jit_state(uc);
    return err;
}

static void refresh_memory_hooks(uc_engine *uc, int type)
{
    if (type & (UC_HOOK_MEM_READ | UC_HOOK_MEM_READ_AFTER |
                UC_HOOK_MEM_WRITE | UC_HOOK_MEM_WRITE_AFTER)) {
        uc->refresh_tlb_hooks(uc);
    }
}

/* Hooks of these types are asked for when an access or an event happens
 * and never by a translator, but for the memory hooks on AArch64. A change
 * of any other hook makes uc_ctl_flush_tb drop the blocks made before. */
static void note_translator_hooks(uc_engine *uc, int type)
{
    const int accesses = UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE |
                         UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER;
    const int events = UC_HOOK_MEM_INVALID | UC_HOOK_INTR |
                       UC_HOOK_INSN_INVALID;

    if (type & ~(events | (uc->arch == UC_ARCH_ARM64 ? 0 : accesses))) {
        uc->tb_state_epoch = uc_next_epoch(uc);
    }
}

UNICORN_EXPORT
uc_err uc_hook_add(uc_engine *uc, uc_hook *hh, int type, void *callback,
                   void *user_data, uint64_t begin, uint64_t end, ...)
{
    int ret = UC_ERR_OK;
    int i = 0;
    const unsigned int valid_hook_types = (1U << UC_HOOK_MAX) - 1;

    UC_INIT(uc);

    if (type <= 0 || ((unsigned int)type & ~valid_hook_types) != 0) {
        restore_jit_state(uc);
        return UC_ERR_HOOK;
    }
    /* The internal x86 instruction counter has a dedicated TB key. */
    if (!(uc->hook_insert && uc->arch == UC_ARCH_X86)) {
        note_translator_hooks(uc, type);
    }

    /* A block is reported to UC_HOOK_BLOCK, with its size, or to
     * UC_HOOK_BLOCK_ICOUNT, with its instruction count. One handle cannot
     * take both kinds, and their ranges cannot overlap. */
    int block_type = type & (UC_HOOK_BLOCK | UC_HOOK_BLOCK_ICOUNT);
    if (block_type == (UC_HOOK_BLOCK | UC_HOOK_BLOCK_ICOUNT)) {
        restore_jit_state(uc);
        return UC_ERR_HOOK;
    }
    if (block_type != 0) {
        int opposite_idx = block_type == UC_HOOK_BLOCK
                               ? UC_HOOK_BLOCK_ICOUNT_IDX
                               : UC_HOOK_BLOCK_IDX;
        for (struct list_item *c = uc->hook[opposite_idx].head; c;
             c = c->next) {
            struct hook *other = c->data;
            if (other->to_delete) {
                continue;
            }
            bool overlaps = begin > end || other->begin > other->end ||
                            (begin <= other->end && other->begin <= end);
            if (overlaps) {
                restore_jit_state(uc);
                return UC_ERR_HOOK_EXIST;
            }
        }
    }

    struct hook *hook = calloc(1, sizeof(struct hook));
    if (hook == NULL) {
        restore_jit_state(uc);
        return UC_ERR_NOMEM;
    }

    hook->begin = begin;
    hook->end = end;
    hook->first = begin > end ? 0 : begin;
    hook->span = begin > end ? UINT64_MAX : end - begin;
    hook->type = type;
    if (type & UC_HOOK_CODE) {
        hook->code_epoch = uc->tb_epoch;
    }
    hook->callback = callback;
    hook->user_data = user_data;
    hook->refs = 0;
    hook->to_delete = false;
    *hh = (uc_hook)hook;

    // UC_HOOK_INSN has an extra argument for instruction ID
    if (type & UC_HOOK_INSN) {
        va_list valist;

        va_start(valist, end);
        hook->insn = va_arg(valist, int);
        va_end(valist);

        if (uc->insn_hook_validate) {
            if (!uc->insn_hook_validate(hook->insn)) {
                free(hook);
                restore_jit_state(uc);
                return UC_ERR_HOOK;
            }
        }

        if (uc->hook_insert) {
            if (hook_insert(&uc->hook[UC_HOOK_INSN_IDX], hook) == NULL) {
                free(hook);
                restore_jit_state(uc);
                return UC_ERR_NOMEM;
            }
        } else {
            if (hook_append(&uc->hook[UC_HOOK_INSN_IDX], hook) == NULL) {
                free(hook);
                restore_jit_state(uc);
                return UC_ERR_NOMEM;
            }
        }

        adjust_hook_entries(uc, UC_HOOK_INSN_IDX, 1);
        if (uc->arch == UC_ARCH_ARM64) {
            /* Whether a system instruction has a hook is decided when it is
             * translated. */
            uc->invalidate_trace(uc, hook);
        }
        restore_jit_state(uc);
        return UC_ERR_OK;
    }

    if (type & UC_HOOK_TCG_OPCODE) {
        va_list valist;

        va_start(valist, end);
        hook->op = va_arg(valist, int);
        hook->op_flags = va_arg(valist, int);
        va_end(valist);

        if (uc->opcode_hook_invalidate) {
            if (!uc->opcode_hook_invalidate(hook->op, hook->op_flags)) {
                free(hook);
                restore_jit_state(uc);
                return UC_ERR_HOOK;
            }
        }

        if (uc->hook_insert) {
            if (hook_insert(&uc->hook[UC_HOOK_TCG_OPCODE_IDX], hook) == NULL) {
                free(hook);
                restore_jit_state(uc);
                return UC_ERR_NOMEM;
            }
        } else {
            if (hook_append(&uc->hook[UC_HOOK_TCG_OPCODE_IDX], hook) == NULL) {
                free(hook);
                restore_jit_state(uc);
                return UC_ERR_NOMEM;
            }
        }

        adjust_hook_entries(uc, UC_HOOK_TCG_OPCODE_IDX, 1);
        /* An opcode call site embeds the hook pointer in generated code. */
        uc->invalidate_trace(uc, hook);
        restore_jit_state(uc);
        return UC_ERR_OK;
    }

    while ((type >> i) > 0) {
        if ((type >> i) & 1) {
            // TODO: invalid hook error?
            if (i < UC_HOOK_MAX) {
                if (uc->hook_insert) {
                    if (hook_insert(&uc->hook[i], hook) == NULL) {
                        free(hook);
                        restore_jit_state(uc);
                        return UC_ERR_NOMEM;
                    }
                } else {
                    if (hook_append(&uc->hook[i], hook) == NULL) {
                        free(hook);
                        restore_jit_state(uc);
                        return UC_ERR_NOMEM;
                    }
                }
                adjust_hook_entries(uc, i, 1);
            }
        }
        i++;
    }

    // we didn't use the hook
    // TODO: return an error?
    if (hook->refs == 0) {
        free(hook);
    } else {
        refresh_memory_hooks(uc, type);
        if (uc->hook_mask & UC_MEMORY_HOOKS) {
            drop_unwatched_blocks(uc);
        }
        /* The internal x86 instruction counter has a dedicated TB key. */
        if ((type & (UC_HOOK_CODE | UC_HOOK_BLOCK | UC_HOOK_BLOCK_ICOUNT |
                     UC_HOOK_EDGE_GENERATED)) &&
            !(uc->hook_insert && uc->arch == UC_ARCH_X86)) {
            uc->invalidate_trace(uc, hook);
        }
    }

    restore_jit_state(uc);
    return ret;
}

UNICORN_EXPORT
uc_err uc_hook_del(uc_engine *uc, uc_hook hh)
{
    int i;
    int removed = 0;
    struct hook *hook = (struct hook *)hh;

    UC_INIT(uc);

    // we can't dereference hook->type if hook is invalid
    // so for now we need to iterate over all possible types to remove the hook
    // which is less efficient
    // an optimization would be to align the hook pointer
    // and store the type mask in the hook pointer.
    for (i = 0; i < UC_HOOK_MAX; i++) {
        if (list_exists(&uc->hook[i], (void *)hook)) {
            /* Deletion of one handle may span several lists. A second
             * request before deferred cleanup must not decrement twice. */
            if (!removed && hook->to_delete) {
                break;
            }
            if (!removed && hh != uc->count_hook &&
                (hook->type &
                 (UC_HOOK_CODE | UC_HOOK_BLOCK | UC_HOOK_BLOCK_ICOUNT |
                  UC_HOOK_TCG_OPCODE))) {
                uc->invalidate_trace(uc, hook);
            }
            hook->to_delete = true;
            removed = hook->type;
            adjust_hook_entries(uc, i, -1);
            hook_append(&uc->hooks_to_del, hook);
        }
    }

    if (hh != uc->count_hook || uc->arch != UC_ARCH_X86) {
        note_translator_hooks(uc, removed);
    }
    refresh_memory_hooks(uc, removed);
    restore_jit_state(uc);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_hook_set_user_data(uc_engine *uc, uc_hook hh, void *user_data)
{
    struct hook *hook = (struct hook *)hh;
    if (hook->type & (UC_HOOK_BLOCK | UC_HOOK_BLOCK_ICOUNT | UC_HOOK_CODE)) {
        if (uc->nested_level) {
            return UC_ERR_ARG;
        }
        UC_INIT(uc);
        uc->invalidate_trace(uc, hook);
        restore_jit_state(uc);
    }
    hook->user_data = user_data;
    return UC_ERR_OK;
}

// TCG helper
// 2 arguments are enough for most opcodes. Load/Store needs 3 arguments but we
// have memory hooks already. We may exceed the maximum arguments of a tcg
// helper but that's easy to extend.
void helper_uc_traceopcode(struct hook *hook, uint64_t arg1, uint64_t arg2,
                           uint32_t size, void *handle, uint64_t address);
void helper_uc_traceopcode(struct hook *hook, uint64_t arg1, uint64_t arg2,
                           uint32_t size, void *handle, uint64_t address)
{
    struct uc_struct *uc = handle;

    /* The instruction is executed also if a stop has been asked for. */
    if (unlikely(hook->to_delete)) {
        return;
    }

    // We did all checks in translation time.
    //
    // This could optimize the case that we have multiple hooks with different
    // opcodes and have one callback per opcode. Note that the assumption don't
    // hold in most cases for uc_tracecode.
    //
    // TODO: Shall we have a flag to allow users to control whether updating PC?
    JIT_CALLBACK_GUARD(((uc_hook_tcg_op_2)hook->callback)(
        uc, address, arg1, arg2, size, hook->user_data));
}

void helper_uc_tracecode(int32_t size, uc_hook_idx index, void *handle,
                         int64_t address);
void helper_uc_tracecode(int32_t size, uc_hook_idx index, void *handle,
                         int64_t address)
{
    struct uc_struct *uc = handle;
    uc_dispatch_trace(uc, index, address, size, UC_RETADDR());
}

UNICORN_EXPORT
uc_err uc_mem_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count)
{
    uint32_t i;
    uc_mem_region *r = NULL;

    UC_INIT_READ(uc);

    *count = uc->mapped_block_count;

    if (*count) {
        r = g_malloc0(*count * sizeof(uc_mem_region));
        if (r == NULL) {
            // out of memory
            restore_jit_state(uc);
            return UC_ERR_NOMEM;
        }
    }

    for (i = 0; i < *count; i++) {
        r[i].begin = mapped_block_begin(uc->mapped_blocks[i]);
        r[i].end = mapped_block_end(uc->mapped_blocks[i]) - 1;
        r[i].perms = uc->mapped_blocks[i]->perms;
    }

    *regions = r;

    restore_jit_state(uc);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_query(uc_engine *uc, uc_query_type type, size_t *result)
{
    UC_INIT_READ(uc);

    switch (type) {
    default:
        return UC_ERR_ARG;

    case UC_QUERY_PAGE_SIZE:
        *result = uc->target_page_size;
        break;

    case UC_QUERY_ARCH:
        *result = uc->arch;
        break;

    case UC_QUERY_MODE:
        /* The CPU may be in another instruction set now. */
        if (uc->query) {
            const uc_err err = uc->query(uc, type, result);

            restore_jit_state(uc);
            return err;
        }
        *result = uc->mode;
        break;

    case UC_QUERY_TIMEOUT:
        /* a callback asks about the run it started */
        *result = uc->nested_level && uc->outer_moved ? uc->nested_timed_out
                                                       : uc->timed_out;
        break;
    }

    restore_jit_state(uc);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_context_alloc(uc_engine *uc, uc_context **context)
{
    struct uc_context **_context = context;
    size_t size = uc_context_size(uc);

    QEMU_BUILD_BUG_ON(offsetof(uc_context, data) != UC_CPU_STATE_ALIGNMENT);
    UC_INIT(uc);

    *_context = qemu_try_memalign(UC_CPU_STATE_ALIGNMENT, size);
    if (*_context) {
        memset(*_context, 0, sizeof(uc_context));
        (*_context)->context_size = size - sizeof(uc_context);
        (*_context)->arch = uc->arch;
        (*_context)->mode = uc->mode;
        (*_context)->fv = NULL;
        restore_jit_state(uc);
        return UC_ERR_OK;
    } else {
        restore_jit_state(uc);
        return UC_ERR_NOMEM;
    }
}

UNICORN_EXPORT
uc_err uc_free(void *mem)
{
    g_free(mem);
    return UC_ERR_OK;
}

UNICORN_EXPORT
size_t uc_context_size(uc_engine *uc)
{
    UC_INIT(uc);

    restore_jit_state(uc);
    if (!uc->context_size) {
        // return the total size of struct uc_context
        return sizeof(uc_context) + uc->cpu_context_size;
    } else {
        return sizeof(uc_context) + uc->context_size(uc);
    }
}

UNICORN_EXPORT
uc_err uc_context_save(uc_engine *uc, uc_context *context)
{
    UC_INIT(uc);
    uc_err ret = UC_ERR_OK;

    /* A failed save leaves only the parts it completed. */
    context->content = 0;
    if (uc->context_content & UC_CTL_CONTEXT_MEMORY) {
        if (!context->fv) {
            context->fv = g_malloc0(sizeof(*context->fv));
        }
        if (!context->fv) {
            restore_jit_state(uc);
            return UC_ERR_NOMEM;
        }
        if (!uc->flatview_copy(uc, context->fv,
                               uc->address_space_memory.current_map, false)) {
            restore_jit_state(uc);
            return UC_ERR_NOMEM;
        }
        /* Contexts with the same memory share a snapshot, and can be restored
         * in any order. */
        if (uc->snapshots->len == 0 || uc->memory_changed) {
            ret = uc_snapshot(uc);
            if (ret != UC_ERR_OK) {
                restore_jit_state(uc);
                return ret;
            }
            uc->last_snapshot++;
            g_array_append_val(uc->snapshots, uc->last_snapshot);
            uc->memory_changed = false;
        }
        context->owner = uc->number;
        context->snapshot = g_array_index(uc->snapshots, uint64_t,
                                          uc->snapshots->len - 1);
        uc->tcg_flush_tlb(uc);
        context->content |= UC_CTL_CONTEXT_MEMORY;
    }

    context->snapshot_level = uc->snapshot_level;

    if (uc->context_content & UC_CTL_CONTEXT_CPU) {
        if (!uc->context_save) {
            memcpy(context->data, uc->cpu->env_ptr, context->context_size);
        } else {
            ret = uc->context_save(uc, context);
        }
        if (ret == UC_ERR_OK) {
            context->content |= UC_CTL_CONTEXT_CPU;
        }
    }
    restore_jit_state(uc);
    return ret;
}

// Keep in mind that we don't a uc_engine when r/w the registers of a context.
static context_reg_rw_t find_context_reg_rw(uc_arch arch, uc_mode mode)
{
    // We believe that the arch/mode pair is correct.
    context_reg_rw_t rw = {default_reg_read, default_reg_write};
    switch (arch) {
    default:
        break;
#ifdef UNICORN_HAS_M68K
    case UC_ARCH_M68K:
        rw.read = reg_read_m68k;
        rw.write = reg_write_m68k;
        break;
#endif
#ifdef UNICORN_HAS_X86
    case UC_ARCH_X86:
        rw.read = reg_read_x86_64;
        rw.write = reg_write_x86_64;
        break;
#endif
#ifdef UNICORN_HAS_ARM
    case UC_ARCH_ARM:
        rw.read = reg_read_arm;
        rw.write = reg_write_arm;
        break;
#endif
#ifdef UNICORN_HAS_ARM64
    case UC_ARCH_ARM64:
        rw.read = reg_read_aarch64;
        rw.write = reg_write_aarch64;
        break;
#endif

#if defined(UNICORN_HAS_MIPS) || defined(UNICORN_HAS_MIPSEL) ||                \
    defined(UNICORN_HAS_MIPS64) || defined(UNICORN_HAS_MIPS64EL)
    case UC_ARCH_MIPS:
        if (mode & UC_MODE_BIG_ENDIAN) {
#ifdef UNICORN_HAS_MIPS
            if (mode & UC_MODE_MIPS32) {
                rw.read = reg_read_mips;
                rw.write = reg_write_mips;
            }
#endif
#ifdef UNICORN_HAS_MIPS64
            if (mode & UC_MODE_MIPS64) {
                rw.read = reg_read_mips64;
                rw.write = reg_write_mips64;
            }
#endif
        } else { // little endian
#ifdef UNICORN_HAS_MIPSEL
            if (mode & UC_MODE_MIPS32) {
                rw.read = reg_read_mipsel;
                rw.write = reg_write_mipsel;
            }
#endif
#ifdef UNICORN_HAS_MIPS64EL
            if (mode & UC_MODE_MIPS64) {
                rw.read = reg_read_mips64el;
                rw.write = reg_write_mips64el;
            }
#endif
        }
        break;
#endif

#ifdef UNICORN_HAS_SPARC
    case UC_ARCH_SPARC:
        if (mode & UC_MODE_SPARC64) {
            rw.read = reg_read_sparc64;
            rw.write = reg_write_sparc64;
        } else {
            rw.read = reg_read_sparc;
            rw.write = reg_write_sparc;
        }
        break;
#endif
#ifdef UNICORN_HAS_PPC
    case UC_ARCH_PPC:
        if (mode & UC_MODE_PPC64) {
            rw.read = reg_read_ppc64;
            rw.write = reg_write_ppc64;
        } else {
            rw.read = reg_read_ppc;
            rw.write = reg_write_ppc;
        }
        break;
#endif
#ifdef UNICORN_HAS_RISCV
    case UC_ARCH_RISCV:
        if (mode & UC_MODE_RISCV32) {
            rw.read = reg_read_riscv32;
            rw.write = reg_write_riscv32;
        } else if (mode & UC_MODE_RISCV64) {
            rw.read = reg_read_riscv64;
            rw.write = reg_write_riscv64;
        }
        break;
#endif
#ifdef UNICORN_HAS_S390X
    case UC_ARCH_S390X:
        rw.read = reg_read_s390x;
        rw.write = reg_write_s390x;
        break;
#endif
#ifdef UNICORN_HAS_TRICORE
    case UC_ARCH_TRICORE:
        rw.read = reg_read_tricore;
        rw.write = reg_write_tricore;
        break;
#endif
    }

    return rw;
}

UNICORN_EXPORT
uc_err uc_context_reg_write(uc_context *ctx, int regid, const void *value)
{
    int setpc = 0;
    size_t size = (size_t)-1;
    return find_context_reg_rw(ctx->arch, ctx->mode)
        .write(ctx->data, ctx->mode | UC_MODE_CONTEXT_REGS, regid, value,
               &size, &setpc);
}

UNICORN_EXPORT
uc_err uc_context_reg_read(uc_context *ctx, int regid, void *value)
{
    size_t size = (size_t)-1;
    return find_context_reg_rw(ctx->arch, ctx->mode)
        .read(ctx->data, ctx->mode | UC_MODE_CONTEXT_REGS, regid, value,
              &size);
}

UNICORN_EXPORT
uc_err uc_context_reg_write2(uc_context *ctx, int regid, const void *value,
                             size_t *size)
{
    int setpc = 0;
    return find_context_reg_rw(ctx->arch, ctx->mode)
        .write(ctx->data, ctx->mode | UC_MODE_CONTEXT_REGS, regid, value, size,
               &setpc);
}

UNICORN_EXPORT
uc_err uc_context_reg_read2(uc_context *ctx, int regid, void *value,
                            size_t *size)
{
    return find_context_reg_rw(ctx->arch, ctx->mode)
        .read(ctx->data, ctx->mode | UC_MODE_CONTEXT_REGS, regid, value,
              size);
}

UNICORN_EXPORT
uc_err uc_context_reg_write_batch(uc_context *ctx, int const *regs,
                                  void *const *vals, int count)
{
    reg_write_t reg_write = find_context_reg_rw(ctx->arch, ctx->mode).write;
    void *env = ctx->data;
    int mode = ctx->mode | UC_MODE_CONTEXT_REGS;
    int setpc = 0;
    int i;

    for (i = 0; i < count; i++) {
        unsigned int regid = regs[i];
        const void *value = vals[i];
        size_t size = (size_t)-1;
        uc_err err = reg_write(env, mode, regid, value, &size, &setpc);
        if (err) {
            return err;
        }
    }

    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_context_reg_read_batch(uc_context *ctx, int const *regs, void **vals,
                                 int count)
{
    reg_read_t reg_read = find_context_reg_rw(ctx->arch, ctx->mode).read;
    void *env = ctx->data;
    int mode = ctx->mode | UC_MODE_CONTEXT_REGS;
    int i;

    for (i = 0; i < count; i++) {
        unsigned int regid = regs[i];
        void *value = vals[i];
        size_t size = (size_t)-1;
        uc_err err = reg_read(env, mode, regid, value, &size);
        if (err) {
            return err;
        }
    }

    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_context_reg_write_batch2(uc_context *ctx, int const *regs,
                                   const void *const *vals, size_t *sizes,
                                   int count)
{
    reg_write_t reg_write = find_context_reg_rw(ctx->arch, ctx->mode).write;
    void *env = ctx->data;
    int mode = ctx->mode | UC_MODE_CONTEXT_REGS;
    int setpc = 0;
    int i;

    for (i = 0; i < count; i++) {
        unsigned int regid = regs[i];
        const void *value = vals[i];
        uc_err err = reg_write(env, mode, regid, value, sizes + i, &setpc);
        if (err) {
            return err;
        }
    }

    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_context_reg_read_batch2(uc_context *ctx, int const *regs,
                                  void *const *vals, size_t *sizes, int count)
{
    reg_read_t reg_read = find_context_reg_rw(ctx->arch, ctx->mode).read;
    void *env = ctx->data;
    int mode = ctx->mode | UC_MODE_CONTEXT_REGS;
    int i;

    for (i = 0; i < count; i++) {
        unsigned int regid = regs[i];
        void *value = vals[i];
        uc_err err = reg_read(env, mode, regid, value, sizes + i);
        if (err) {
            return err;
        }
    }

    return UC_ERR_OK;
}

/* Whether UC still has the memory that CONTEXT saved: a restore of an older
 * snapshot takes it away. */
static bool snapshot_is_there(const uc_engine *uc, const uc_context *context)
{
    const unsigned at = context->snapshot_level - 1;

    return context->owner == uc->number && at < uc->snapshots->len &&
           g_array_index(uc->snapshots, uint64_t, at) == context->snapshot;
}

UNICORN_EXPORT
uc_err uc_context_restore(uc_engine *uc, uc_context *context)
{
    UC_INIT(uc);
    uc_err ret;

    /* The CPU of a context is one of this kind. ARM cores differ in their
     * numbers of protected regions, and take those that they have. */
    if (context->arch != uc->arch ||
        (!uc->context_size && context->context_size != uc->cpu_context_size)) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }
    /* Restore only parts the context holds: a context saved without its
     * memory has no memory map to restore. */
    if (uc->context_content &
        (UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY) & ~context->content) {
        restore_jit_state(uc);
        return UC_ERR_ARG;
    }
    if (uc->context_content & UC_CTL_CONTEXT_MEMORY) {
        if (!snapshot_is_there(uc, context)) {
            restore_jit_state(uc);
            return UC_ERR_ARG;
        }
        uc->snapshot_level = context->snapshot_level;
        g_array_set_size(uc->snapshots, uc->snapshot_level);
        if (!uc->flatview_copy(uc, uc->address_space_memory.current_map,
                               context->fv, true)) {
            restore_jit_state(uc);
            return UC_ERR_NOMEM;
        }
        ret = uc_restore_latest_snapshot(uc);
        uc_take_code(uc);
        if (ret != UC_ERR_OK) {
            restore_jit_state(uc);
            return ret;
        }
        uc_snapshot(uc);
        uc->memory_changed = false;
        /* RAM allocation hints describe the live block list. Restoring
         * them from a snapshot could reintroduce an obsolete tail. */
        uc->tcg_flush_tlb(uc);
    }

    if (uc->context_content & UC_CTL_CONTEXT_CPU) {
        const uint64_t trace_pc = uc->nested_level ? outer_code(uc).pc : 0;

        if (!uc->context_restore) {
            memcpy(uc->cpu->env_ptr, context->data, context->context_size);
            ret = UC_ERR_OK;
        } else {
            ret = uc->context_restore(uc, context);
        }
        /* In a callback, the restored state has its own PC: the block in
         * flight stops, as for a PC write, and the run goes on from that
         * PC. A callback that restores the address it runs for lets the
         * block go on, which reloads the registers after it. The Thumb and
         * MIPS16 bits of a PC are not part of the address. */
        if (ret == UC_ERR_OK && uc->nested_level) {
            uint64_t mask = ~(uint64_t)0;
            if (uc->arch == UC_ARCH_ARM || uc->arch == UC_ARCH_MIPS) {
                mask = ~(uint64_t)1;
            }
            if ((uc->get_pc(uc) & mask) != (trace_pc & mask)) {
                request_pc_change(uc);
            }
        }
        restore_jit_state(uc);
        return ret;
    }
    restore_jit_state(uc);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_context_free(uc_context *context)
{
    if (context->fv) {
        free(context->fv->ranges);
        g_free(context->fv);
    }
    qemu_vfree(context);
    return UC_ERR_OK;
}

typedef struct _uc_ctl_exit_request {
    uint64_t *array;
    size_t len;
} uc_ctl_exit_request;

static inline gboolean uc_read_exit_iter(gpointer key, gpointer val,
                                         gpointer data)
{
    uc_ctl_exit_request *req = (uc_ctl_exit_request *)data;

    req->array[req->len++] = *(uint64_t *)key;

    return false;
}

UNICORN_EXPORT
uc_err uc_ctl(uc_engine *uc, uc_control_type control, ...)
{
    int rw, type;
    uc_err err = UC_ERR_OK;
    va_list args;

    /* Every control counts, the ones that only read as well. */
    ++uc->api_epoch;
    // MSVC Would do signed shift on signed integers.
    rw = (uint32_t)control >> 30;
    type = (control & ((1 << 16) - 1));
    va_start(args, control);

    switch (type) {
    case UC_CTL_UC_MODE: {
        if (rw == UC_CTL_IO_READ) {
            int *pmode = va_arg(args, int *);
            *pmode = uc->mode;
        } else {
            err = UC_ERR_ARG;
        }
        break;
    }

    case UC_CTL_UC_ARCH: {
        if (rw == UC_CTL_IO_READ) {
            int *arch = va_arg(args, int *);
            *arch = uc->arch;
        } else {
            err = UC_ERR_ARG;
        }
        break;
    }

    case UC_CTL_UC_TIMEOUT: {
        if (rw == UC_CTL_IO_READ) {
            uint64_t *arch = va_arg(args, uint64_t *);
            *arch = uc->timeout;
        } else {
            err = UC_ERR_ARG;
        }
        break;
    }

    case UC_CTL_UC_PAGE_SIZE: {
        if (rw == UC_CTL_IO_READ) {

            UC_INIT(uc);

            uint32_t *page_size = va_arg(args, uint32_t *);
            *page_size = uc->target_page_size;

            restore_jit_state(uc);
        } else {
            uint32_t page_size = va_arg(args, uint32_t);
            int bits = 0;

            if (uc->init_done) {
                err = UC_ERR_ARG;
                break;
            }

            if (uc->arch != UC_ARCH_ARM && uc->arch != UC_ARCH_ARM64) {
                err = UC_ERR_ARG;
                break;
            }

            if (page_size == 0 || (page_size & (page_size - 1))) {
                err = UC_ERR_ARG;
                break;
            }

            // Bits is used to calculate the mask
            while (page_size > 1) {
                bits++;
                page_size >>= 1;
            }

            uc->target_bits = bits;

            err = UC_ERR_OK;
        }

        break;
    }

    case UC_CTL_UC_USE_EXITS: {
        if (rw == UC_CTL_IO_WRITE) {
            int use_exits = va_arg(args, int);

            save_jit_state(uc);
            uc_drop_exits(uc);
            /* Re-enabling starts from an empty exit list. */
            if (!use_exits && uc->ctl_exits != NULL) {
                g_tree_remove_all(uc->ctl_exits);
            }
            uc->use_exits = use_exits != 0;
            uc_drop_exits(uc);
            restore_jit_state(uc);
            if (uc->publish_run) {
                uc->publish_run(uc);
            }
        } else {
            err = UC_ERR_ARG;
        }
        break;
    }

    case UC_CTL_UC_EXITS_CNT: {

        UC_INIT(uc);

        if (!uc->use_exits) {
            err = UC_ERR_ARG;
        } else if (rw == UC_CTL_IO_READ) {
            size_t *exits_cnt = va_arg(args, size_t *);
            *exits_cnt = g_tree_nnodes(uc->ctl_exits);
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;
    }

    case UC_CTL_UC_EXITS: {

        UC_INIT(uc);

        if (!uc->use_exits) {
            err = UC_ERR_ARG;
        } else if (rw == UC_CTL_IO_READ) {
            uint64_t *exits = va_arg(args, uint64_t *);
            size_t cnt = va_arg(args, size_t);
            if (cnt < g_tree_nnodes(uc->ctl_exits)) {
                err = UC_ERR_ARG;
            } else {
                uc_ctl_exit_request req;
                req.array = exits;
                req.len = 0;

                g_tree_foreach(uc->ctl_exits, uc_read_exit_iter, (void *)&req);
            }
        } else if (rw == UC_CTL_IO_WRITE) {
            uint64_t *exits = va_arg(args, uint64_t *);
            size_t cnt = va_arg(args, size_t);

            uc_drop_exits(uc);
            g_tree_remove_all(uc->ctl_exits);

            for (size_t i = 0; i < cnt; i++) {
                uc_add_exit(uc, exits[i]);
            }
            uc_drop_exits(uc);
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;
    }

    case UC_CTL_CPU_MODEL: {
        if (rw == UC_CTL_IO_READ) {

            UC_INIT(uc);

            int *model = va_arg(args, int *);
            *model = uc->cpu_model;

            save_jit_state(uc);
        } else {
            int model = va_arg(args, int);

            if (model < 0 || uc->init_done) {
                err = UC_ERR_ARG;
                break;
            }

            if (uc->arch == UC_ARCH_X86) {
                if (model >= UC_CPU_X86_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
            } else if (uc->arch == UC_ARCH_ARM) {
                if (model >= UC_CPU_ARM_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }

                if (uc->mode & UC_MODE_BIG_ENDIAN) {
                    // These cpu models don't support big endian code access.
                    if (model <= UC_CPU_ARM_CORTEX_A15 &&
                        model >= UC_CPU_ARM_CORTEX_A7) {
                        err = UC_ERR_ARG;
                        break;
                    }
                }
            } else if (uc->arch == UC_ARCH_ARM64) {
                if (model >= UC_CPU_ARM64_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
            } else if (uc->arch == UC_ARCH_MIPS) {
                if (uc->mode & UC_MODE_32 && model >= UC_CPU_MIPS32_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }

                if (uc->mode & UC_MODE_64 && model >= UC_CPU_MIPS64_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
            } else if (uc->arch == UC_ARCH_PPC) {
                // UC_MODE_PPC32 == UC_MODE_32
                if (uc->mode & UC_MODE_32 && model >= UC_CPU_PPC32_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }

                if (uc->mode & UC_MODE_64 && model >= UC_CPU_PPC64_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
            } else if (uc->arch == UC_ARCH_RISCV) {
                if (uc->mode & UC_MODE_32 && model >= UC_CPU_RISCV32_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }

                if (uc->mode & UC_MODE_64 && model >= UC_CPU_RISCV64_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
            } else if (uc->arch == UC_ARCH_S390X) {
                if (model >= UC_CPU_S390X_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
            } else if (uc->arch == UC_ARCH_SPARC) {
                if (uc->mode & UC_MODE_32 && model >= UC_CPU_SPARC32_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
                if (uc->mode & UC_MODE_64 && model >= UC_CPU_SPARC64_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
            } else if (uc->arch == UC_ARCH_M68K) {
                if (model >= UC_CPU_M68K_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
            } else if (uc->arch == UC_ARCH_TRICORE) {
                if (model >= UC_CPU_TRICORE_ENDING) {
                    err = UC_ERR_ARG;
                    break;
                }
            } else {
                err = UC_ERR_ARG;
                break;
            }

            uc->cpu_model = model;

            err = UC_ERR_OK;
        }
        break;
    }

    case UC_CTL_TB_REQUEST_CACHE: {

        UC_INIT(uc);

        if (rw == UC_CTL_IO_READ_WRITE) {
            uint64_t addr = va_arg(args, uint64_t);
            uc_tb *tb = va_arg(args, uc_tb *);
            err = uc->uc_gen_tb(uc, addr, tb);
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;
    }

    case UC_CTL_TB_REMOVE_CACHE: {

        UC_INIT(uc);

        if (rw == UC_CTL_IO_WRITE) {
            uint64_t addr = va_arg(args, uint64_t);
            uint64_t end = va_arg(args, uint64_t);
            if (end <= addr) {
                err = UC_ERR_ARG;
            } else {
                uc->uc_invalidate_tb(uc, addr, end - addr);
            }
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;
    }

    case UC_CTL_TB_FLUSH:

        UC_INIT(uc);

        if (rw == UC_CTL_IO_WRITE) {
            uc->tb_recheck(uc);
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;

    case UC_CTL_TLB_FLUSH:

        UC_INIT(uc);

        if (rw == UC_CTL_IO_WRITE) {
            uc->tcg_flush_tlb(uc);
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;

    case UC_CTL_TLB_TYPE: {

        UC_INIT(uc);

        if (rw == UC_CTL_IO_WRITE) {
            int mode = va_arg(args, int);
            err = uc->set_tlb(uc, mode);
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;
    }

    case UC_CTL_TCG_BUFFER_SIZE: {
        if (rw == UC_CTL_IO_WRITE) {
            uint32_t size = va_arg(args, uint32_t);
            uc->tcg_buffer_size = size;
        } else {

            UC_INIT(uc);

            uint32_t *size = va_arg(args, uint32_t *);
            *size = uc->tcg_buffer_size;

            restore_jit_state(uc);
        }
        break;
    }

    case UC_CTL_CONTEXT_MODE:

        UC_INIT(uc);

        if (rw == UC_CTL_IO_WRITE) {
            int mode = va_arg(args, int);
            uc->context_content = mode;
            err = UC_ERR_OK;
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;

    case UC_CTL_PAUTH_SIGN: {

        UC_INIT(uc);

        if (rw == UC_CTL_IO_READ_WRITE) {
            uint64_t ptr = va_arg(args, uint64_t);
            int key = va_arg(args, int);
            uint64_t diversifier = va_arg(args, uint64_t);
            uint64_t *signed_ptr = va_arg(args, uint64_t *);
            if (uc->pauth_sign != NULL) {
                err = uc->pauth_sign(uc, ptr, key, diversifier, signed_ptr);
            } else {
                err = UC_ERR_ARG;
            }
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;
    }

    case UC_CTL_PAUTH_STRIP: {

        UC_INIT(uc);

        if (rw == UC_CTL_IO_READ_WRITE) {
            uint64_t ptr = va_arg(args, uint64_t);
            int key = va_arg(args, int);
            uint64_t *stripped_ptr = va_arg(args, uint64_t *);
            if (uc->pauth_strip != NULL) {
                err = uc->pauth_strip(uc, ptr, key, stripped_ptr);
            } else {
                err = UC_ERR_ARG;
            }
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;
    }

    case UC_CTL_PAUTH_AUTH: {

        UC_INIT(uc);

        if (rw == UC_CTL_IO_READ_WRITE) {
            uint64_t ptr = va_arg(args, uint64_t);
            int key = va_arg(args, int);
            uint64_t diversifier = va_arg(args, uint64_t);
            bool *valid = va_arg(args, bool *);
            if (uc->pauth_auth != NULL) {
                err = uc->pauth_auth(uc, ptr, key, diversifier, valid);
            } else {
                err = UC_ERR_ARG;
            }
        } else {
            err = UC_ERR_ARG;
        }

        restore_jit_state(uc);
        break;
    }
    case UC_CTL_INVALID_ADDR:
        if (rw == UC_CTL_IO_READ) {
            uint64_t *invalid_addr = va_arg(args, uint64_t *);
            *invalid_addr = uc->invalid_addr;
        } else {
            err = UC_ERR_ARG;
        }
        break;

    case UC_CTL_UC_PREALLOC: {
        if (rw == UC_CTL_IO_WRITE) {
#if defined(WIN32) && defined(WIN32_ENABLE_VEH)
            int prealloc = va_arg(args, int);

            // Must be decided before the code gen buffer is allocated.
            if (uc->init_done) {
                err = UC_ERR_ARG;
            } else {
                uc->prealloc = (bool)prealloc;
            }
#elif defined(WIN32)
            // The VEH lazy-commit path is compiled out, so preallocation is
            // mandatory on Windows. Refuse to disable it; enabling it is
            // already the effective behavior.
            int prealloc = va_arg(args, int);

            if (uc->init_done || !prealloc) {
                err = UC_ERR_ARG;
            }
#else
            // Not applicable on Linux/macOS: the code gen buffer is always
            // committed and there is no VEH to opt out of.
            err = UC_ERR_ARG;
#endif
        } else {
            err = UC_ERR_ARG;
        }
        break;
    }

    default:
        err = UC_ERR_ARG;
        break;
    }

    va_end(args);

    return err;
}

static uc_err uc_snapshot(struct uc_struct *uc)
{
    if (uc->snapshot_level == INT32_MAX) {
        return UC_ERR_RESOURCE;
    }
    uc->snapshot_level++;
    return UC_ERR_OK;
}

static uc_err uc_restore_latest_snapshot(struct uc_struct *uc)
{
    MemoryRegion *subregion, *subregion_next, *mr, *initial_mr;
    int level;

    /* Free the copies made since the snapshot first. An unmap below rebuilds
     * the memory map, which must not take in a copy freed after it: the map
     * would keep a pointer to it. */
    QTAILQ_FOREACH(subregion, &uc->system_memory->subregions, subregions_link)
    {
        /* A newer container still needs its original block for unmap. */
        if (subregion->priority < uc->snapshot_level) {
            uc->memory_filter_subregions(subregion, uc->snapshot_level);
        }
    }
    QTAILQ_FOREACH_SAFE(subregion, &uc->system_memory->subregions,
                        subregions_link, subregion_next)
    {
        if (subregion->priority >= uc->snapshot_level) {
            uc->memory_unmap(uc, subregion);
        }
    }

    for (size_t i = uc->unmapped_regions->len; i-- > 0;) {
        mr = g_array_index(uc->unmapped_regions, MemoryRegion *, i);
        /* same dirty hack as in memory_moveout see qemu/softmmu/memory.c:
         * a region that stays out keeps its level, for an older snapshot */
        level = (intptr_t)mr->container;

        if (level < uc->snapshot_level) {
            break;
        }
        /* A mapping created and then removed between snapshots has no
         * place in the older map. Its address may already be in use. */
        if (mr->priority >= uc->snapshot_level) {
            mr->container = NULL;
            mr->destructor(mr);
            g_free(mr);
            g_array_remove_range(uc->unmapped_regions, i, 1);
            continue;
        }
        if (memory_overlap(uc, mr->addr, int128_get64(mr->size))) {
            return UC_ERR_MAP;
        }
        mr->container = NULL;
        /* Free the copies while the region is out of the memory map, which
         * moving it in rebuilds: a map with a copy in it would keep a
         * pointer to it. */
        uc->memory_filter_subregions(mr, uc->snapshot_level);
        /* The original block has the lowest priority and comes last. */
        initial_mr = QTAILQ_LAST(&mr->subregions);
        uc->memory_movein(uc, mr);
        mem_map(uc, initial_mr ? initial_mr : mr);
        g_array_remove_range(uc->unmapped_regions, i, 1);
    }
    uc->snapshot_level--;

    return UC_ERR_OK;
}

#ifdef UNICORN_TRACER
uc_tracer *get_tracer()
{
    static uc_tracer tracer;
    return &tracer;
}

void trace_start(uc_tracer *tracer, trace_loc loc)
{
    tracer->starts[loc] = get_clock();
}

void trace_end(uc_tracer *tracer, trace_loc loc, const char *fmt, ...)
{
    va_list args;
    int64_t end = get_clock();

    va_start(args, fmt);

    vfprintf(stderr, fmt, args);

    va_end(args);

    fprintf(stderr, "%.6fus\n",
            (double)(end - tracer->starts[loc]) / (double)(1000));
}
#endif
