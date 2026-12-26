/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-19: shared trace dispatch. */
/* Modified by NeverD contributors, 2026-12-25: every hook is told of code
 * that runs before a stop. */
#ifndef UNICORN_UC_TRACE_H
#define UNICORN_UC_TRACE_H

#include "uc_priv.h"
#include "tcg/tcg-apple-jit.h"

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
    if (unlikely(uc_requests(uc) & UC_REQUEST_STOP_OR_FETCH) && !stop_waits &&
        uc_trace_leaves(uc, retaddr, what)) {
        return;
    }

    for (item = uc->hook[index].head; item && (hook = item->data);
         item = item->next) {
        if (hook->to_delete) {
            continue;
        }

        /* An invalid instruction can notify only the synthetic counter,
         * which is always registered ahead of user observers. */
        if (!size) {
            if (index == UC_HOOK_CODE_IDX && uc->count_hook) {
                JIT_CALLBACK_GUARD(((uc_cb_hookcode_t)hook->callback)(
                    uc, address, size, hook->user_data));
            }
            return;
        }

        if (HOOK_BOUND_CHECK(hook, address)) {
            JIT_CALLBACK_GUARD(((uc_cb_hookcode_t)hook->callback)(
                uc, address, size, hook->user_data));
        }
        if (unlikely(uc_requests(uc) & UC_REQUEST_STOP_OR_FETCH) &&
            !stop_waits && uc_trace_leaves(uc, retaddr, what)) {
            break;
        }
    }
}

#endif
