/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Copyright (c) 2026 NeverD contributors
 */
/* Modified by NeverD contributors, 2026-12-31: countdown operands. */
/* Modified by NeverD contributors, 2026-12-31: independent register clears. */
/* Modified by NeverD contributors, 2026-12-31: increasing loop counters. */
#ifndef I386_SCALAR_LOOP_H
#define I386_SCALAR_LOOP_H

#include "scalar.h"

#ifdef X86_SHORT_NATIVE
/* Arithmetic flags preceding first_live_flags are dead. The last live
 * binary update, if included, uses the same lazy flags as scalar execution. */
typedef struct X86ShortPlan {
    unsigned count;
    unsigned used;
    unsigned written;
    CCOp cc;
} X86ShortPlan;

X86ShortEntry x86_compile_short(CPUState *cpu, const X86ShortBlock *block,
                                const X86ShortPlan *plan);
#endif

/* Keep each inline prefix smaller than one TCG high-water allowance. */
#define X86_LOOP_MAX_INSNS 24
#define X86_LOOP_MIN_TRIPS 8
/* Bound the work done probing adjacent translations on a loop entry. */
#define X86_LOOP_WINDOW_PAGES 16
/* A loop that has left its window in fewer trips than this so many times in
 * turn is left to its block, first for the lower number of trips, and for
 * twice as many each time that it does so again. */
#define X86_LOOP_FEW_TRIPS 32
#define X86_LOOP_SHORT_VISITS 4
#define X86_LOOP_WAIT_FIRST 64
#define X86_LOOP_WAIT_MOST 4096

enum X86LoopAccess {
    X86_LOOP_READ = 1,
    X86_LOOP_WRITE = 2,
    X86_LOOP_INDEXED = 4,
    X86_LOOP_SSE2 = 8,
    X86_LOOP_KEEP_CARRY = 16,
    X86_LOOP_STACK = 32,
    X86_LOOP_CMOV = 64,
    X86_LOOP_TABLE = 128,
    X86_LOOP_WIDTH_SHIFT = 8, /* Remaining bits encode the access size. */
};

/* A closed set of non-faulting register operations. The backend selects
 * an encoding from the decoded operation and its own register assignment. */
typedef enum X86PackedOp {
    PACKED_INVALID,
    PACKED_PADDB, PACKED_PADDW, PACKED_PADDD, PACKED_PADDQ,
    PACKED_PSUBB, PACKED_PSUBW, PACKED_PSUBD, PACKED_PSUBQ,
    PACKED_PAND, PACKED_PANDN, PACKED_POR, PACKED_PXOR,
    PACKED_PMULLW, PACKED_PCMPEQB, PACKED_PCMPEQW, PACKED_PCMPEQD,
    PACKED_PCMPGTB, PACKED_PCMPGTW, PACKED_PCMPGTD, PACKED_PADDSB,
    PACKED_PADDSW, PACKED_PADDUB, PACKED_PADDUW, PACKED_PSUBSB,
    PACKED_PSUBSW, PACKED_PSUBUB, PACKED_PSUBUW,
} X86PackedOp;

/* Track a common width and at most one source per destination. Keep this
 * separate from the accumulated changes so a rejected branch cannot
 * alter the plan for an already accepted prefix. */
typedef struct X86CountdownRegs {
    unsigned written, wide;
    int8_t source[CPU_NB_REGS]; /* -1 for no register addend */
    unsigned inputs, wide_inputs;
    unsigned cleared; /* Only SUB r,r or XOR r,r, never read elsewhere */
    unsigned nonunit; /* May advance by more than one per latch */
    int progression;  /* Source advancing by a constant, if any */
    int doubled;      /* Independent destination of ADD r,r */
    bool check_range;
} X86CountdownRegs;

/* Consecutive JNE latches can test the same decreasing register before
 * reaching a common slow exit. Combine the updates only on a path
 * proved to take every branch up to the final latch. With a final
 * compare, the increment itself belongs to the accumulated updates. */
typedef struct X86CountdownRun {
    X86ScalarInsn counter;
    X86CountdownRegs regs;
    /* Per pass, add delta + factor * source at entry. For a register
     * added only to itself, factor counts the doublings instead. */
    target_ulong delta[CPU_NB_REGS];
    int factor[CPU_NB_REGS];
    X86ScalarInsn carry;
    unsigned carry_step;
    target_ulong after_carry, after_source;
    target_ulong next;
    unsigned steps, insns;
} X86CountdownRun;

typedef struct X86ScalarLoop {
    X86CountdownRun run;
    X86ScalarInsn ops[X86_LOOP_MAX_INSNS];
    unsigned body;
    unsigned select; /* index of a forward Jcc, or zero for a linear body */
    unsigned joins;  /* Branch targets for disjoint conditional regions. */
    unsigned extent;
    unsigned before; /* An earlier same-page latch, for a rotated body. */
    unsigned icount;
    unsigned used;
    unsigned written;
    unsigned vectors;
    unsigned vector_writes;
    int carry;
    bool reads_counter;
    bool count_cl; /* An operation takes its count from CL. */
    unsigned carry_kept; /* Counts by CL that pass the saved carry on. */
    unsigned flag_sources; /* Operations a CMOV or SETcc reads the flags of. */
    bool flagless;  /* The latch is the LOOP instruction, which writes no flag. */
    int flags_from; /* The body operation a LOOP latch leaves the flags of. */
    unsigned stride_shift; /* Log2 of the positive counter increment. */
    uint8_t condition; /* Back edge with the counter on the left. */
    bool reversed;     /* The guest CMP has the limit on the left. */
    const X86ScalarInsn *limit; /* CMP after an increasing counter, if any */
    const X86ScalarInsn *bias; /* LEA of the actual compared value. */
    const X86ScalarInsn *memory;
    X86ScalarInsn stack; /* Lowest address of the complete leaf frame. */
    unsigned access;
    X86ScalarInsn table; /* Second span, with an optional output cursor. */
    unsigned table_access;
    unsigned table_ops; /* Body operations using the second RAM span. */
    unsigned output_updates; /* One increment per conditional store. */
    bool output_zext; /* The address uses a zero-extended dword cursor. */
} X86ScalarLoop;

typedef struct X86RegisterLink {
    X86ScalarInsn ops[X86_LOOP_MAX_INSNS];
    unsigned read, written;
    unsigned count;
    unsigned target;
    target_ulong dispatch_pc;
    unsigned last_flags;
    unsigned last_binary; /* Last full flag producer, count if absent. */
    bool save_flags;
    bool write_source;
    CCOp input_cc, cc;
} X86RegisterLink;

bool x86_plan_register_link(CPUState *cpu, const TranslationBlock *tb,
                            X86RegisterLink *link);
void x86_settle_flags(CPUX86State *env);

/* Some instructions of a block, or behind it */
typedef struct X86CodePart {
    target_ulong pc;
    unsigned insns, size;
} X86CodePart;

/* The loop that begins with PART, which is all of the block or goes up to its
 * first conditional jump. */
bool x86_plan_loop(CPUState *cpu, const TranslationBlock *tb,
                   const X86CodePart *part, X86ScalarLoop *loop);
bool x86_plan_head(CPUState *cpu, const TranslationBlock *tb,
                   const X86CodePart *head);
/* Loops that have the same one forget each other's. */
static inline unsigned x86_loop_record(const TranslationBlock *tb)
{
    return (tb->pc ^ tb->pc >> 6) % X86_LOOP_RECORDS;
}

uintptr_t x86_loop_enter(CPUX86State *env, const TranslationBlock *tb,
                         target_ulong addr, unsigned access);

#endif
