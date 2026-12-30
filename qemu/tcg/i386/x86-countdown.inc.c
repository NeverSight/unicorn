/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Register updates on repeated conditional paths in the x86-64 TCG backend.
 * Copyright (c) 2026 NeverD contributors
 */
/* Sum the counter at entry to each completed pass. With p passes, k
 * decrements per pass and final value c, the sum is p*c + k*p*(p+1)/2.
 * Halve the even factor of p*(p-1) before multiplying to retain every
 * low bit on overflow. Adding p gives the triangular number for p. */
static void tcg_out_countdown_sum(TCGContext *s, const X86CountdownRun *run,
                                  TCGReg count, TCGReg passes, TCGReg sum,
                                  TCGReg tmp, bool repeat)
{
    if (!repeat) {
        tcg_out_modrm_offset(s, OPC_LEA | P_REXW, sum, count, run->steps);
        return;
    }
    tcg_out_mov(s, TCG_TYPE_I64, sum, passes);
    tcg_out_shifti(s, SHIFT_SHR | P_REXW, sum, 1);
    tcg_out_modrm_offset(s, OPC_LEA | P_REXW, tmp, passes, -1);
    tgen_arithi(s, ARITH_OR | P_REXW, tmp, 1, 0);
    tcg_out_modrm(s, OPC_IMUL_GvEv | P_REXW, sum, tmp);
    tgen_arithr(s, ARITH_ADD | P_REXW, sum, passes);
    if (run->steps != 1) {
        tcg_out_modrm(s, OPC_IMUL_GvEvIz | P_REXW, sum, sum);
        tcg_out32(s, run->steps);
    }
    tcg_out_mov(s, TCG_TYPE_I64, tmp, count);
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
        tcg_out_modrm_offset(s, OPC_LEA | w, source, count,
                             run->steps - run->carry_step);
        tgen_arithr(s, test | w, result, source);
    }
    tcg_out_modrm(s, OPC_SETCC | JCC_JB, 0, result);
    tcg_out_ext8u(s, result, result);
}

/* One bounded pass of monotonic countdown branches. When the last
 * branch returns to the start, accumulate whole passes while polling
 * cancellation and apply each independent register update once. */
static void tcg_out_countdown_run(TCGContext *s, TranslationBlock *tb,
                                  const X86ScalarLoop *loop)
{
    const X86CountdownRun *run = &loop->run;
    const X86ScalarInsn *counter = &run->counter;
    const int decr = (int)offsetof(ArchCPU, neg.icount_decr.u32) -
                     (int)offsetof(ArchCPU, env);
    int w = counter->wide ? P_REXW : 0;
    bool repeat = run->next == tb->pc;
    bool dec = counter->op == SC_DEC;
    bool keep = dec && run->carry.op == SC_INVALID;
    TCGReg sum = TCG_REG_R8, scaled = TCG_REG_R9;
    TCGLabel *normal = gen_new_label(s);
    TCGReg count = TCG_REG_RAX, passes = TCG_REG_RCX, tmp = TCG_REG_RDX;

    /* Each update uses at most MOVABS, two IMULs, two ADDs and
     * a store. Include the entry guard and both flag calculations. */
    QEMU_BUILD_BUG_ON(40 * CPU_NB_REGS + 352 > TCG_HIGHWATER);
    tb->x86_loop_size = MAX(loop->extent, tb->size);
    tcg_out_loop_guard(s, tb, NULL, keep ? X86_LOOP_KEEP_CARRY : 0,
                       -1, false, normal);
    tcg_out_ld(s, w ? TCG_TYPE_I64 : TCG_TYPE_I32, count, TCG_AREG0,
               offsetof(CPUX86State, regs[counter->dst]));
    tgen_arithi(s, ARITH_CMP | w, count, run->steps, 0);
    tcg_out_jxx(s, JCC_JB, normal, 0);
    if (repeat) {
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
    } else {
        tgen_arithi(s, ARITH_SUB | w, count, run->steps, 0);
    }

    if (run->uses_counter) {
        tcg_out_countdown_sum(s, run, count, passes, sum, tmp, repeat);
    }
    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if (run->written & (1u << r)) {
            int wide = run->wide & (1u << r) ? P_REXW : 0;
            tcg_out_movi(s, wide ? TCG_TYPE_I64 : TCG_TYPE_I32, tmp,
                         run->delta[r]);
            if (repeat) {
                tcg_out_modrm(s, OPC_IMUL_GvEv | wide, tmp, passes);
            }
            if (run->factor[r]) {
                tcg_out_modrm(s, OPC_IMUL_GvEvIz | wide, scaled, sum);
                tcg_out32(s, run->factor[r]);
                tgen_arithr(s, ARITH_ADD | wide, tmp, scaled);
            }
            tcg_out_modrm_offset(s, OPC_ARITH_GvEv | wide, tmp, TCG_AREG0,
                                 offsetof(CPUX86State, regs[r]));
            tcg_out_st(s, TCG_TYPE_I64, tmp, TCG_AREG0,
                       offsetof(CPUX86State, regs[r]));
        }
    }
    tcg_out_st(s, TCG_TYPE_I64, count, TCG_AREG0,
               offsetof(CPUX86State, regs[counter->dst]));
    if (keep) {
        tcg_out_ld(s, TCG_TYPE_I32, tmp, TCG_AREG0,
                   offsetof(X86CPU, loop_carry) - offsetof(X86CPU, env));
    } else if (dec) {
        tcg_out_countdown_carry(s, run, count);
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
