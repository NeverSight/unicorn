/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Copyright (c) 2026 NeverD contributors
 */
#ifndef I386_SCALAR_LOOP_H
#define I386_SCALAR_LOOP_H

#include "scalar.h"

/* Keep each inline prefix smaller than one TCG high-water allowance. */
#define X86_LOOP_MAX_INSNS 24
#define X86_LOOP_MIN_TRIPS 8

enum X86LoopAccess {
    X86_LOOP_READ = 1,
    X86_LOOP_WRITE = 2,
    X86_LOOP_INDEXED = 4,
    X86_LOOP_WIDTH_SHIFT = 3, /* Remaining bits encode the access size. */
};

typedef struct X86ScalarLoop {
    X86ScalarInsn ops[X86_LOOP_MAX_INSNS];
    unsigned body;
    unsigned select; /* index of a forward Jcc, or zero for a linear body */
    unsigned extent;
    unsigned used;
    unsigned written;
    int carry;
    bool reads_counter;
    const X86ScalarInsn *memory;
    unsigned access;
} X86ScalarLoop;

bool x86_plan_loop(CPUState *cpu, const TranslationBlock *tb,
                   X86ScalarLoop *loop);
uintptr_t x86_loop_enter(CPUX86State *env, const TranslationBlock *tb,
                         target_ulong addr, unsigned access);

#endif
