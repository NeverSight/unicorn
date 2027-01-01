/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-19: shared trace dispatch. */
/* Modified by NeverD contributors, 2026-12-25: every hook is told of code
 * that runs before a stop.
 * Modified by NeverD contributors, 2026-12-26: fewer tests around a hook.
 * Modified by NeverD contributors, 2027-01-01: pin the translated caller
 * before a stop check or a block callback. */
#ifndef UNICORN_UC_TRACE_H
#define UNICORN_UC_TRACE_H

#include "uc_priv.h"
#include "tcg/tcg-apple-jit.h"

/* Apple Clang can sink GETPC() into an outlined cold function, whose
 * return address is in the helper rather than the translated block.
 * Use the address before branching, without emitting a host instruction. */
static inline QEMU_ALWAYS_INLINE void uc_keep_caller(uintptr_t retaddr)
{
#if defined(__APPLE__) && defined(__aarch64__) && defined(__clang__)
    __asm__ volatile("" : : "r"(retaddr));
#else
    (void)retaddr;
#endif
}

/* Whether the run leaves in front of what the next hook would be told of.
 * Another thread that stops it may not have raised the exit flag yet. Without
 * the flag the run would go on past what no hook has been told of. */
static QEMU_NOINLINE QEMU_UNUSED_FUNC bool
uc_trace_leaves(uc_engine *uc, uintptr_t retaddr, enum uc_fetched what)
{
    if (uc_fetch_waits(uc) && !uc->fetch_again(uc, retaddr, what)) {
        return true;
    }
    if (uc->stop_request) {
        break_translation_loop(uc);
        return true;
    }
    return false;
}

/* An invalid instruction can notify only the synthetic counter, which is
 * always registered ahead of user observers. */
static QEMU_NOINLINE QEMU_UNUSED_FUNC void uc_count_invalid(uc_engine *uc,
                                                            uint64_t address)
{
    struct list_item *item = uc->hook[UC_HOOK_CODE_IDX].head;
    struct hook *hook;

    while (item && (hook = item->data) && hook->to_delete) {
        item = item->next;
    }
    if (item) {
        JIT_CALLBACK_GUARD(((uc_cb_hookcode_t)hook->callback)(uc, address, 0,
                                                              hook->user_data));
    }
}

/* Specialize ordinary block and instruction events where the hook index
 * is known. Callbacks can append or delete observers while walking the
 * list, so do not snapshot its tail or cache the next item. RETADDR says
 * which instruction is reported, or the first of which block: see
 * uc_fetch_again_t. */
static inline QEMU_ALWAYS_INLINE void
uc_dispatch_trace(uc_engine *uc, uc_hook_idx index, uint64_t address,
                  uint32_t size, uintptr_t retaddr)
{
    struct list_item *item;
    struct hook *hook;
    const bool stop_waits = index & UC_HOOK_FLAG_STOP_WAITS;
    index &= UC_HOOK_IDX_MASK;
    const enum uc_fetched what =
        index == UC_HOOK_CODE_IDX ? UC_FETCH_INSN : UC_FETCH_BLOCK;

    /* The run leaves in front of what it does not report here, and reports
     * it when it is taken up there. */
    if (unlikely(uc_stop_or_fetch(uc)) && !stop_waits &&
        uc_trace_leaves(uc, retaddr, what)) {
        return;
    }

    if (unlikely(!size)) {
        if (index == UC_HOOK_CODE_IDX && uc->count_hook) {
            uc_count_invalid(uc, address);
        }
        return;
    }

    for (item = uc->hook[index].head; item && (hook = item->data);
         item = item->next) {
        if (hook->to_delete) {
            continue;
        }

        if (HOOK_BOUND_CHECK(hook, address)) {
            JIT_CALLBACK_GUARD(((uc_cb_hookcode_t)hook->callback)(
                uc, address, size, hook->user_data));
        }
        if (unlikely(uc_stop_or_fetch(uc)) && !stop_waits &&
            uc_trace_leaves(uc, retaddr, what)) {
            break;
        }
    }
}

#endif
