/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Register updates on repeated conditional paths in the x86-64 TCG backend.
 * Copyright (c) 2026 NeverD contributors
 */
/* Modified by NeverD contributors, 2026-12-31: countdown operands. */
/* Modified by NeverD contributors, 2026-12-31: independent register clears. */
/* Modified by NeverD contributors, 2026-12-31: increasing loop counters. */
/* Sum a source at entry to each of p passes. For a fixed increment d
 * and initial value a, the sum is p*a + d*p*(p-1)/2. A descending
 * counter is already at its final value c: use p*c + steps*p*(p+1)/2. */
static void tcg_out_countdown_sum(TCGContext *s, const X86CountdownRun *run,
                                  TCGReg count, TCGReg passes, TCGReg sum,
                                  TCGReg tmp, bool repeat)
{
    int reg = run->regs.progression;
    /* Only descending counters have already moved to the end. The
     * increment of an ascending counter is a regular register update. */
    bool counter = reg == run->counter.dst &&
                   !(run->regs.written & (1u << reg));

    if (!repeat) {
        if (counter) {
            tcg_out_modrm_offset(s, OPC_LEA | P_REXW, sum, count, run->steps);
        } else {
            tcg_out_ld(s, TCG_TYPE_I64, sum, TCG_AREG0,
                       offsetof(CPUX86State, regs[reg]));
        }
        return;
    }
    /* Halve the even factor before multiplying to retain every low bit. */
    tcg_out_mov(s, TCG_TYPE_I64, sum, passes);
    tcg_out_shifti(s, SHIFT_SHR | P_REXW, sum, 1);
    tcg_out_modrm_offset(s, OPC_LEA | P_REXW, tmp, passes, -1);
    tgen_arithi(s, ARITH_OR | P_REXW, tmp, 1, 0);
    tcg_out_modrm(s, OPC_IMUL_GvEv | P_REXW, sum, tmp);
    if (counter) {
        tgen_arithr(s, ARITH_ADD | P_REXW, sum, passes);
        if (run->steps != 1) {
            tcg_out_modrm(s, OPC_IMUL_GvEvIz | P_REXW, sum, sum);
            tcg_out32(s, run->steps);
        }
        tcg_out_mov(s, TCG_TYPE_I64, tmp, count);
    } else {
        if (run->delta[reg] != 1) {
            tcg_out_movi(s, TCG_TYPE_I64, tmp, run->delta[reg]);
            tcg_out_modrm(s, OPC_IMUL_GvEv | P_REXW, sum, tmp);
        }
        tcg_out_ld(s, TCG_TYPE_I64, tmp, TCG_AREG0,
                   offsetof(CPUX86State, regs[reg]));
    }
    tcg_out_modrm(s, OPC_IMUL_GvEv | P_REXW, tmp, passes);
    tgen_arithr(s, ARITH_ADD | P_REXW, sum, tmp);
}

/* DEC consumes the carry of the final ADD/SUB. Reconstruct its result
 * before any following INC, DEC or LEA, then test the original source. */
static void tcg_out_countdown_carry(TCGContext *s, const X86CountdownRun *run,
                                    TCGReg count)
{
    const X86ScalarInsn *op = &run->carry;
    int w = op->wide ? P_REXW : 0;
    int test = op->op == SC_ADD ? ARITH_CMP : ARITH_ADD;
    TCGReg result = TCG_REG_RDX, source = TCG_REG_RCX;
    if (run->after_carry) {
        tcg_out_movi(s, TCG_TYPE_I64, source, run->after_carry);
    }
    tcg_out_ld(s, w ? TCG_TYPE_I64 : TCG_TYPE_I32, result, TCG_AREG0,
               offsetof(CPUX86State, regs[op->dst]));
    if (run->after_carry) {
        tgen_arithr(s, ARITH_SUB | w, result, source);
    }
    if (op->immediate) {
        tgen_arithi(s, test | w, result, op->value, 1);
    } else {
        if (op->src == run->counter.dst) {
            tcg_out_modrm_offset(s, OPC_LEA | w, source, count,
                                 run->steps - run->carry_step);
        } else if (run->after_source) {
            tcg_out_movi(s, TCG_TYPE_I64, source, -run->after_source);
            tcg_out_modrm_offset(s, OPC_ARITH_GvEv | w, source, TCG_AREG0,
                                 offsetof(CPUX86State, regs[op->src]));
        } else {
            tcg_out_ld(s, w ? TCG_TYPE_I64 : TCG_TYPE_I32, source, TCG_AREG0,
                       offsetof(CPUX86State, regs[op->src]));
        }
        tgen_arithr(s, test | w, result, source);
    }
    tcg_out_modrm(s, OPC_SETCC | JCC_JB, 0, result);
    tcg_out_ext8u(s, result, result);
}

/* Evaluate k doublings as a shift by k-1 and one final ADD for CF.
 * For k above the width both outputs are zero. Test the pass count
 * before multiplying it, so even a wrapped shift count is harmless. */
static void tcg_out_countdown_double(TCGContext *s, const X86CountdownRun *run,
                                     bool repeat)
{
    int reg = run->regs.doubled;
    int n = run->factor[reg];
    int w = run->regs.wide & (1u << reg) ? P_REXW : 0;
    TCGReg passes = TCG_REG_RCX, value = TCG_REG_R8, carry = TCG_REG_RDX;

    tcg_debug_assert(n > 0);
    if (!repeat) {
        tcg_out_movi(s, TCG_TYPE_I32, passes, 1);
    }
    tcg_out_movi(s, TCG_TYPE_I32, carry, 0);
    tcg_out_ld(s, w ? TCG_TYPE_I64 : TCG_TYPE_I32, value, TCG_AREG0,
               offsetof(CPUX86State, regs[reg]));
    tgen_arithi(s, ARITH_CMP | P_REXW, passes, (w ? 64 : 32) / n, 0);
    tcg_out_cmov(s, TCG_COND_GTU, w, value, carry);
    if (n != 1) {
        tcg_out_modrm(s, OPC_IMUL_GvEvIz, passes, passes);
        tcg_out32(s, n);
    }
    tgen_arithi(s, ARITH_SUB, passes, 1, 0);
    tcg_out_modrm(s, OPC_SHIFT_cl | w, SHIFT_SHL, value);
    tgen_arithr(s, ARITH_ADD | w, value, value);
    tcg_out_modrm(s, OPC_SETCC | JCC_JB, 0, carry);
    tcg_out_st(s, TCG_TYPE_I64, value, TCG_AREG0,
               offsetof(CPUX86State, regs[reg]));
}

/* Apply a constant contribution once per pass. The sum of a changing
 * source already includes all passes, so add it after scaling. */
static void tcg_out_countdown_updates(TCGContext *s, const X86CountdownRun *run,
                                      TCGReg count, bool repeat)
{
    const X86CountdownRegs *regs = &run->regs;
    TCGReg passes = TCG_REG_RCX, tmp = TCG_REG_RDX;
    TCGReg sum = TCG_REG_R8, scaled = TCG_REG_R9;

    if (regs->progression >= 0) {
        tcg_out_countdown_sum(s, run, count, passes, sum, tmp, repeat);
    }
    for (int r = 0; r < CPU_NB_REGS; ++r) {
        int w = regs->wide & (1u << r) ? P_REXW : 0;
        int src = regs->source[r];
        int factor = run->factor[r];

        if (!(regs->written & (1u << r)) || r == regs->doubled) {
            continue;
        }
        if (regs->cleared & (1u << r)) {
            tcg_out_sti(s, TCG_TYPE_I64, 0, TCG_AREG0,
                        offsetof(CPUX86State, regs[r]));
            continue;
        }
        tcg_debug_assert(!factor || src >= 0);
        tcg_out_movi(s, w ? TCG_TYPE_I64 : TCG_TYPE_I32, tmp, run->delta[r]);
        if (factor && src != regs->progression) {
            tcg_out_modrm_offset(s, OPC_IMUL_GvEvIz | w, scaled, TCG_AREG0,
                                 offsetof(CPUX86State, regs[src]));
            tcg_out32(s, factor);
            tgen_arithr(s, ARITH_ADD | w, tmp, scaled);
        }
        if (repeat) {
            tcg_out_modrm(s, OPC_IMUL_GvEv | w, tmp, passes);
        }
        if (factor && src == regs->progression) {
            tcg_out_modrm(s, OPC_IMUL_GvEvIz | w, scaled, sum);
            tcg_out32(s, factor);
            tgen_arithr(s, ARITH_ADD | w, tmp, scaled);
        }
        tcg_out_modrm_offset(s, OPC_ARITH_GvEv | w, tmp, TCG_AREG0,
                             offsetof(CPUX86State, regs[r]));
        tcg_out_st(s, TCG_TYPE_I64, tmp, TCG_AREG0,
                   offsetof(CPUX86State, regs[r]));
    }
    if (regs->doubled >= 0) {
        tcg_out_countdown_double(s, run, repeat);
    }
}

/* Count complete passes and leave any unprocessed trips in count. */
static void tcg_out_count_passes(TCGContext *s, const X86CountdownRun *run,
                                 TCGReg count, TCGReg passes, int w)
{
    const int decr = (int)offsetof(ArchCPU, neg.icount_decr.u32) -
                     (int)offsetof(ArchCPU, env);

    /* Bound the interval between stop checks by the same guest
     * instruction limit as an ordinary translation block. */
    unsigned batch = TCG_MAX_INSNS / run->insns;
    unsigned decrement = batch * run->steps;
    TCGLabel *again = gen_new_label(s), *done = gen_new_label(s);
    TCGLabel *tail = gen_new_label(s);
    tcg_out_movi(s, TCG_TYPE_I32, passes, 0);
    if (batch > 1) {
        tgen_arithi(s, ARITH_CMP | w, count, decrement, 0);
        tcg_out_jxx(s, JCC_JB, tail, 1);
    }
    tcg_out_label(s, again, s->code_ptr);
    tgen_arithi(s, ARITH_SUB | w, count, decrement, 0);
    tgen_arithi(s, ARITH_ADD | P_REXW, passes, batch, 0);
    tcg_out_modrm_offset(s, OPC_ARITH_EvIb, ARITH_CMP, TCG_AREG0, decr);
    tcg_out8(s, 0);
    tcg_out_jxx(s, JCC_JS, done, 1);
    tgen_arithi(s, ARITH_CMP | w, count, decrement, 0);
    tcg_out_jxx(s, JCC_JAE, again, 1);
    tcg_out_label(s, tail, s->code_ptr);
    if (batch > 1 && run->steps == 1) {
        tgen_arithr(s, ARITH_ADD | P_REXW, passes, count);
        tcg_out_movi(s, TCG_TYPE_I32, count, 0);
    } else if (batch > 1) {
        TCGLabel *rest = gen_new_label(s);
        tcg_out_label(s, rest, s->code_ptr);
        tgen_arithi(s, ARITH_CMP | w, count, run->steps, 0);
        tcg_out_jxx(s, JCC_JB, done, 1);
        tgen_arithi(s, ARITH_SUB | w, count, run->steps, 0);
        tgen_arithi(s, ARITH_ADD | P_REXW, passes, 1, 0);
        tcg_out_jxx(s, JCC_JMP, rest, 1);
    }
    tcg_out_label(s, done, s->code_ptr);
}

/* The distance is an exact multiple of the stride and the trip count
 * fits in a signed dword. Keep it in a nonvolatile register across the
 * entry guard and leave the last iteration to its regular translation. */
static void tcg_out_countup_run(TCGContext *s, TranslationBlock *tb,
                                const X86CountdownRun *run, TCGReg trips,
                                TCGLabel *normal)
{
    TCGReg left = TCG_REG_RBX, passes = TCG_REG_RCX;

    QEMU_BUILD_BUG_ON(36 * CPU_NB_REGS + 448 > TCG_HIGHWATER);
    tcg_out_mov(s, TCG_TYPE_I32, left, trips);
    if (run->regs.check_range) {
        /* A dword source of a wide read changes exactly once per
         * iteration by INC or DEC. Both endpoints must fit a dword. */
        int reg = run->regs.progression;
        int op = run->delta[reg] == 1 ? ARITH_ADD : ARITH_SUB;
        TCGReg start = TCG_REG_RAX, end = TCG_REG_RDX;

        tcg_out_ld(s, TCG_TYPE_I64, start, TCG_AREG0,
                   offsetof(CPUX86State, regs[reg]));
        tcg_out_mov(s, TCG_TYPE_I64, end, start);
        tgen_arithr(s, op | P_REXW, end, left);
        tgen_arithr(s, ARITH_OR | P_REXW, end, start);
        tcg_out_shifti(s, SHIFT_SHR | P_REXW, end, 32);
        tcg_out_jxx(s, JCC_JNE, normal, 0);
    }
    tcg_out_loop_guard(s, tb, NULL, 0, -1, false, normal);
    tgen_arithi(s, ARITH_SUB, left, 1, 0);
    tcg_out_count_passes(s, run, left, passes, 0);
    tcg_out_countdown_updates(s, run, left, true);
}

/* One bounded pass of monotonic countdown branches. When the last
 * branch returns to the start, accumulate whole passes while polling
 * cancellation and apply each independent register update once. */
static void tcg_out_countdown_run(TCGContext *s, TranslationBlock *tb,
                                  const X86ScalarLoop *loop)
{
    const X86CountdownRun *run = &loop->run;
    const X86ScalarInsn *counter = &run->counter;
    int w = counter->wide ? P_REXW : 0;
    bool repeat = run->next == tb->pc;
    bool dec = counter->op == SC_DEC;
    bool keep = dec && run->carry.op == SC_INVALID;
    TCGReg sum = TCG_REG_R8;
    TCGLabel *normal = gen_new_label(s);
    TCGReg count = TCG_REG_RAX, passes = TCG_REG_RCX, tmp = TCG_REG_RDX;

    /* With byte displacements, each ordinary update fits in 36 bytes:
     * MOVABS, IMUL from memory, ADD, IMUL, ADD from memory and a store.
     * Reserve the rest for the guards, pass loop, sum, one doubled
     * register, flags and exit. The counter has its own store. */
    QEMU_BUILD_BUG_ON(offsetof(CPUX86State, regs[CPU_NB_REGS - 1]) > INT8_MAX);
    QEMU_BUILD_BUG_ON(36 * (CPU_NB_REGS - 1) + 448 > TCG_HIGHWATER);
    tb->x86_loop_size = MAX(loop->extent, tb->size);
    tcg_out_loop_guard(s, tb, NULL, keep ? X86_LOOP_KEEP_CARRY : 0,
                       -1, false, normal);
    tcg_out_ld(s, w ? TCG_TYPE_I64 : TCG_TYPE_I32, count, TCG_AREG0,
               offsetof(CPUX86State, regs[counter->dst]));
    tgen_arithi(s, ARITH_CMP | w, count, run->steps, 0);
    tcg_out_jxx(s, JCC_JB, normal, 0);
    if (run->regs.check_range) {
        /* A wide read must see the actual dword progression, even before
         * its first write. At most one unit step per latch bounds every
         * intermediate value by the initial value plus or minus count.
         * Fall back if count or either endpoint is outside a dword. */
        tcg_out_ld(s, TCG_TYPE_I64, tmp, TCG_AREG0,
                   offsetof(CPUX86State, regs[run->regs.progression]));
        tcg_out_mov(s, TCG_TYPE_I64, sum, tmp);
        tgen_arithr(s, ARITH_ADD | P_REXW, sum, count);
        tgen_arithr(s, ARITH_SUB | P_REXW, tmp, count);
        tgen_arithr(s, ARITH_OR | P_REXW, sum, tmp);
        tgen_arithr(s, ARITH_OR | P_REXW, sum, count);
        tcg_out_shifti(s, SHIFT_SHR | P_REXW, sum, 32);
        tcg_out_jxx(s, JCC_JNE, normal, 0);
    }
    if (repeat) {
        tcg_out_count_passes(s, run, count, passes, w);
    } else {
        tgen_arithi(s, ARITH_SUB | w, count, run->steps, 0);
    }

    tcg_out_countdown_updates(s, run, count, repeat);
    tcg_out_st(s, TCG_TYPE_I64, count, TCG_AREG0,
               offsetof(CPUX86State, regs[counter->dst]));
    if (keep) {
        tcg_out_ld(s, TCG_TYPE_I32, tmp, TCG_AREG0,
                   offsetof(X86CPU, loop_carry) - offsetof(X86CPU, env));
    } else if (dec) {
        if (run->regs.cleared & (1u << run->carry.dst)) {
            /* SUB and XOR with equal operands both clear CF. */
            tcg_out_movi(s, TCG_TYPE_I32, tmp, 0);
        } else if (run->carry.dst != run->regs.doubled) {
            tcg_out_countdown_carry(s, run, count);
        }
    } else {
        tcg_out_movi(s, TCG_TYPE_I32, tmp, 1);
    }
    CCOp cc = dec ? (w ? CC_OP_DECQ : CC_OP_DECL)
                  : (w ? CC_OP_SUBQ : CC_OP_SUBL);
    tcg_out_st(s, TCG_TYPE_I64, tmp, TCG_AREG0, offsetof(CPUX86State, cc_src));
    tcg_out_st(s, TCG_TYPE_I64, count, TCG_AREG0, offsetof(CPUX86State, cc_dst));
    tcg_out_sti(s, TCG_TYPE_I32, cc, TCG_AREG0, offsetof(CPUX86State, cc_op));

    tcg_out_movi(s, TCG_TYPE_I64, tmp, run->next);
    tcg_out_movi(s, TCG_TYPE_I64, passes, tb->pc + loop->extent);
    tcg_out_cmp(s, count, 0, 1, w);
    tcg_out_cmov(s, TCG_COND_EQ, P_REXW, tmp, passes);
    tcg_out_st(s, TCG_TYPE_I64, tmp, TCG_AREG0, offsetof(CPUX86State, eip));
    tcg_out_mov(s, TCG_TYPE_PTR, tcg_target_call_iarg_regs[0], TCG_AREG0);
    tcg_out_call(s, (tcg_insn_unit *)helper_lookup_tb_ptr);
    tcg_out_modrm(s, OPC_GRP5, EXT5_JMPN_Ev, TCG_REG_RAX);
    tcg_out_label(s, normal, s->code_ptr);
}
