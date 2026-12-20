/* Unicorn Emulator Engine */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */
/* Modified by NeverD contributors, 2026-12-19: shared trace dispatch. */
#ifndef UNICORN_UC_TRACE_H
#define UNICORN_UC_TRACE_H

#include "uc_priv.h"
#include "tcg/tcg-apple-jit.h"

/* Specialize ordinary block and instruction events where the hook index
 * is known. Callbacks can append or delete observers while walking the
 * list, so do not snapshot its tail or cache the next item. */
static inline QEMU_ALWAYS_INLINE void
uc_dispatch_trace(uc_engine *uc, uc_hook_idx index, uint64_t address,
                  uint32_t size)
{
    struct list_item *item;
    struct hook *hook;
    bool no_stop = index & UC_HOOK_FLAG_NO_STOP;
    index &= UC_HOOK_IDX_MASK;

    if (uc->stop_request) {
        if (!no_stop) {
            return;
        }
        revert_uc_emu_stop(uc);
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
        if (uc->stop_request) {
            if (!no_stop) {
                break;
            }
            /* Preserve the indivisible execution of ARM IT blocks. */
            revert_uc_emu_stop(uc);
        }
    }
}

#endif
