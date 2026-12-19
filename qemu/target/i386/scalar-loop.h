/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Copyright (c) 2026 NeverD contributors
 */
#ifndef I386_SCALAR_LOOP_H
#define I386_SCALAR_LOOP_H

#include "scalar.h"

/* Keep each inline prefix smaller than one TCG high-water allowance. */
#define X86_LOOP_MAX_INSNS 24
#define X86_LOOP_MIN_TRIPS 8

typedef struct X86ScalarLoop {
    X86ScalarInsn ops[X86_LOOP_MAX_INSNS];
    unsigned body;
    unsigned used;
    unsigned written;
    int carry;
    bool reads_counter;
} X86ScalarLoop;

bool x86_plan_loop(CPUState *cpu, const TranslationBlock *tb,
                   X86ScalarLoop *loop);
uint32_t x86_loop_enter(CPUX86State *env, const TranslationBlock *tb);

#endif
