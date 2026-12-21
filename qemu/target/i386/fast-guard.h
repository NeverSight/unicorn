/* SPDX-License-Identifier: GPL-2.0-or-later
 * Publish the run state that guarded register exits test beside the CPU.
 * Copyright (c) 2026 NeverD contributors
 */
#ifndef X86_FAST_GUARD_H
#define X86_FAST_GUARD_H

/* Nonzero keeps every guarded exit on its normal path: a nested run, an
 * exit list or any observer. The exit is read only when the guard is zero.
 * Execution entry publishes this inline; callbacks that change observers,
 * nesting or the exit list publish it through x86_refresh_fast_guard. */
static inline void x86_publish_fast_guard(struct uc_struct *uc)
{
    CPUNegativeOffsetState *neg = cpu_neg(uc->cpu);

    neg->x86_fast_guard = uc->nested_level != 1 || uc->use_exits ||
                          uc->active_hook_entries;
    neg->x86_fast_exit = uc->exits[0];
}

#endif
