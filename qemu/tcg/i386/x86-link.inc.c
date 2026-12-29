/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Guarded register branches in the x86-64 TCG backend.
 * Copyright (c) 2026 NeverD contributors
 */
/* Materialize only the live carry bit for a following INC or DEC.
 * An ADD carried iff the result is below its addend, and a comparison still
 * has both of its operands. Reversing a SUB with ADD sets CF exactly when the
 * original subtraction borrowed. */
static void tcg_out_link_carry(TCGContext *s, CCOp cc)
{
    if (cc == CC_OP_LOGICL || cc == CC_OP_LOGICQ) {
        tcg_out_movi(s, TCG_TYPE_I32, TCG_REG_RDX, 0);
        return;
    }
    bool wide = cc == CC_OP_ADDQ || cc == CC_OP_SUBQ || cc == CC_OP_CMPQ;
    int op = cc == CC_OP_SUBL || cc == CC_OP_SUBQ ? ARITH_ADD : ARITH_CMP;
    tcg_out_ld(s, wide ? TCG_TYPE_I64 : TCG_TYPE_I32, TCG_REG_RDX, TCG_AREG0,
               offsetof(CPUX86State, cc_dst));
    tcg_out_modrm_offset(s, OPC_ARITH_GvEv | (op << 3) | (wide ? P_REXW : 0),
                         TCG_REG_RDX, TCG_AREG0, offsetof(CPUX86State, cc_src));
    tcg_out_modrm(s, OPC_SETCC | JCC_JB, 0, TCG_REG_EDX);
    tcg_out_ext8u(s, TCG_REG_EDX, TCG_REG_EDX);
}

/* All guest writes wait for the target comparison. The slow path
 * re-enters the original block with no CPU state changes. */
static bool tcg_out_register_link(TCGContext *s, TranslationBlock *tb)
{
    static const TCGReg available[] = {
        TCG_REG_RCX, TCG_REG_RBX, TCG_REG_RDI, TCG_REG_RSI,
        TCG_REG_R8, TCG_REG_R9, TCG_REG_R10, TCG_REG_R11,
        TCG_REG_R12, TCG_REG_R13, TCG_REG_R14, TCG_REG_R15,
    };
    const int decr = (int)offsetof(ArchCPU, neg.icount_decr.u32) -
                     (int)offsetof(ArchCPU, env);
    X86RegisterLink link;
    TCGReg regs[CPU_NB_REGS];
    unsigned assigned = 0;
    TCGReg cc = TCG_REG_RDX;
    TCGLabel *normal, *settle = NULL, *settled = NULL;
    unsigned used, body;
    bool compact;
    unsigned slot = !!tb->x86_dispatch_reg;

    if (!s->tb_jmp_insn_offset ||
        !x86_plan_register_link(s->uc->cpu, tb, &link)) {
        return false;
    }
    used = link.read | link.written;
    if (ctpop32(used) > ARRAY_SIZE(available)) {
        return false;
    }
    /* MOVABS is the longest accepted operation. GPR loads/stores
     * use RBP + disp8. From the first short forward branch allow
     * 9 bytes for the CC tag test, 3 for a saved result, 9 for the
     * target test, 7 for CC_DST, 8 for the aligned jump, twice 7 for
     * EIP, 10 for the TB pointer and 6 for the return branch. Writing a
     * different CC tag needs a further 10 bytes. Settling the flags takes 7
     * for the test, 6 for a branch, 3 and 13 for the call, and 5 for the way
     * back. */
    enum {
        MaxOp = 10, MaxGpr = 4, MaxTail = 9 + 3 + 9 + 7 + 8 + 14 + 10 + 6,
        MaxSettle = 7 + 6 + 3 + 13 + 5
    };
    /* MSVC C does not fold an array subscript inside offsetof here. */
    QEMU_BUILD_BUG_ON(offsetof(CPUX86State, regs) +
                      (CPU_NB_REGS - 1) * sizeof(((CPUX86State *)0)->regs[0]) >
                      INT8_MAX);
    QEMU_BUILD_BUG_ON(CC_OP_CMPQ > INT8_MAX);
    QEMU_BUILD_BUG_ON(X86_LOOP_MAX_INSNS * MaxOp +
                      2 * ARRAY_SIZE(available) * MaxGpr + 192 > TCG_HIGHWATER);
    body = link.count * MaxOp +
           (ctpop32(link.read) + ctpop32(link.written)) * MaxGpr;
    compact = !slot && !link.write_source &&
              body + MaxTail + (link.input_cc != link.cc ? 10 : 0) +
                  (link.input_cc != CC_OP_DYNAMIC ? MaxSettle : 0) <= INT8_MAX;
    normal = gen_new_label(s);
    /* One comparison rejects a pending exit request and any run in which
     * guarded exits are unsafe: nesting, an exit list or an observer. */
    QEMU_BUILD_BUG_ON(offsetof(CPUNegativeOffsetState, x86_fast_guard) !=
                      offsetof(CPUNegativeOffsetState, icount_decr) +
                          sizeof(uint32_t));
    tcg_out_modrm_offset(s, OPC_ARITH_EvIb | P_REXW, ARITH_CMP, TCG_AREG0, decr);
    tcg_out8(s, 0);
    tcg_out_jxx(s, JCC_JNE, normal, 0);

    /* The selected exit was outside this block at translation.
     * Only enter while it remains on the same side. RCX holds no guest
     * state before the register loads below. */
    const int exit_ofs = (int)offsetof(ArchCPU, neg.run_exit) -
                         (int)offsetof(ArchCPU, env);
    bool after = s->uc->exits[0] >= tb->pc + tb->size;
    uint64_t bound = after ? tb->pc + tb->size : tb->pc;
    if ((int64_t)bound == (int32_t)bound) {
        tcg_out_modrm_offset(s, OPC_ARITH_EvIz | P_REXW, ARITH_CMP, TCG_AREG0,
                             exit_ofs);
        tcg_out32(s, bound);
        tcg_out_jxx(s, after ? JCC_JB : JCC_JAE, normal, compact);
    } else {
        tcg_out_movi(s, TCG_TYPE_I64, TCG_REG_RCX, bound);
        tcg_out_modrm_offset(s, OPC_CMP_GvEv | P_REXW, TCG_REG_RCX, TCG_AREG0,
                             exit_ofs);
        tcg_out_jxx(s, after ? JCC_JA : JCC_JBE, normal, compact);
    }

    if (slot) {
        /* -2 includes one trailing immediate byte in RIP-relative
         * addressing. The normal path executes both guest branches. */
        tcg_out_modrm_offset(s, OPC_ARITH_EbIb, ARITH_CMP, -2,
                             (intptr_t)&tb->x86_dispatch_ready);
        tcg_out8(s, 0);
        tcg_out_jxx(s, JCC_JE, normal, 0);
        /* The skipped dispatcher must not be the exit. The side check
         * already refuses it when it lies on the excluded side. */
        bool covered = after ? link.dispatch_pc < bound
                             : link.dispatch_pc >= bound;
        if (!covered) {
            if ((int64_t)link.dispatch_pc == (int32_t)link.dispatch_pc) {
                tcg_out_modrm_offset(s, OPC_ARITH_EvIz | P_REXW, ARITH_CMP,
                                     TCG_AREG0, exit_ofs);
                tcg_out32(s, link.dispatch_pc);
            } else {
                tcg_out_movi(s, TCG_TYPE_I64, TCG_REG_RCX, link.dispatch_pc);
                tcg_out_modrm_offset(s, OPC_CMP_GvEv | P_REXW, TCG_REG_RCX,
                                     TCG_AREG0, exit_ofs);
            }
            tcg_out_jxx(s, JCC_JE, normal, 0);
        }
    }

    /* A full flag producer in this block kills the incoming flags. */
    if (link.input_cc != CC_OP_DYNAMIC) {
        tcg_out_modrm_offset(s, OPC_ARITH_EvIb, ARITH_CMP, TCG_AREG0,
                             offsetof(CPUX86State, cc_op));
        tcg_out8(s, link.input_cc);
        if (link.input_cc >= CC_OP_INCB && link.input_cc <= CC_OP_DECQ) {
            settle = gen_new_label(s);
            settled = gen_new_label(s);
            tcg_out_jxx(s, JCC_JNE, settle, 0);
            tcg_out_label(s, settled, s->code_ptr);
        } else {
            tcg_out_jxx(s, JCC_JNE, normal, compact);
        }
        if (link.write_source) {
            tcg_out_link_carry(s, link.input_cc);
        }
    }
    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if (used & (1u << r)) {
            regs[r] = available[assigned++];
            if (link.read & (1u << r)) {
                tcg_out_ld(s, TCG_TYPE_I64, regs[r], TCG_AREG0,
                           offsetof(CPUX86State, regs[r]));
            }
        }
    }
    for (unsigned i = 0; i < link.count; ++i) {
        const X86ScalarInsn *op = &link.ops[i];
        bool carry = false;
        if (link.write_source && i == link.last_binary) {
            if (i != link.last_flags) {
                /* SETB replaces the low byte after ADD or SUB. Logical
                 * operations clear carry even if lowered to MOVZX. */
                tcg_out_movi(s, TCG_TYPE_I32, TCG_REG_RDX, 0);
                carry = true;
            } else if (op->immediate) {
                tcg_out_movi(s, TCG_TYPE_I64, TCG_REG_RDX, op->value);
            } else {
                tcg_out_mov(s, TCG_TYPE_I64, TCG_REG_RDX, regs[op->src]);
            }
        }
        tcg_out_loop_op(s, op, regs, regs[op->dst], carry, TCG_REG_RAX,
                        -1, 0, op->value);
        if (link.cc != CC_OP_DYNAMIC && i == link.last_flags) {
            cc = regs[op->dst];
            if (link.save_flags) {
                tcg_out_mov(s, TCG_TYPE_I64, TCG_REG_RAX, cc);
                cc = TCG_REG_RAX;
            }
        }
    }
    tcg_out_modrm_offset(s, OPC_CMP_GvEv | P_REXW, regs[link.target], -1,
                         (intptr_t)&tb->x86_linked_pc);
    TCGLabel *match = gen_new_label(s);
    TCGLabel *miss = NULL;
    if (slot) {
        /* The miss path is out of line. Stores, the patched exit and its
         * reset path take at most 102 bytes, so a short branch reaches. */
        QEMU_BUILD_BUG_ON(CPU_NB_REGS * 4 + 7 + 7 + 10 + 8 + 7 + 10 + 5 > 127);
        miss = gen_new_label(s);
        tcg_out_jxx(s, JCC_JNE, miss, 1);
    } else {
        tcg_out_jxx(s, JCC_JNE, normal, compact);
    }
    tcg_out_label(s, match, s->code_ptr);

    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if (link.written & (1u << r)) {
            tcg_out_st(s, TCG_TYPE_I64, regs[r], TCG_AREG0,
                       offsetof(CPUX86State, regs[r]));
        }
    }
    if (link.cc != CC_OP_DYNAMIC) {
        tcg_out_st(s, TCG_TYPE_I64, cc, TCG_AREG0,
                   offsetof(CPUX86State, cc_dst));
        if (link.write_source) {
            tcg_out_st(s, TCG_TYPE_I64, TCG_REG_RDX, TCG_AREG0,
                       offsetof(CPUX86State, cc_src));
        }
        if (link.input_cc != link.cc) {
            tcg_out_sti(s, TCG_TYPE_I32, link.cc, TCG_AREG0,
                        offsetof(CPUX86State, cc_op));
        }
    }
    /* As with goto_tb, a linked successor needs no stored EIP. Only the
     * reset path returns to the loop, which looks the target up. */
    tcg_out_direct_jump(s, slot);
    set_jmp_reset_offset(s, slot);
    if (slot) {
        tcg_out_st(s, TCG_TYPE_I64, regs[link.target], TCG_AREG0,
                   offsetof(CPUX86State, eip));
    } else {
        /* The block behind this prefix leaves by the same jump, and has
         * something else in that register. Either has compared the target
         * with this word. */
        tcg_out_modrm_offset(s, OPC_MOVL_GvEv | P_REXW, TCG_REG_RAX, -1,
                             (intptr_t)&tb->x86_linked_pc);
        tcg_out_st(s, TCG_TYPE_I64, TCG_REG_RAX, TCG_AREG0,
                   offsetof(CPUX86State, eip));
    }
    tcg_out_movi(s, TCG_TYPE_PTR, TCG_REG_RAX, (uintptr_t)tb | slot);
    tcg_out_branch(s, 0, s->tb_ret_addr);
    if (miss) {
        /* A reset slot can learn a new destination: commit the block and
         * leave through the unpatched exit with the computed EIP. */
        tcg_out_label(s, miss, s->code_ptr);
        tcg_out_modrm_offset(s, OPC_ARITH_EvIb | P_REXW, ARITH_CMP, -2,
                             (intptr_t)&tb->jmp_dest[1]);
        tcg_out8(s, 0);
        tcg_out_jxx(s, JCC_JNE, normal, 0);
        tcg_out_jxx(s, JCC_JMP, match, 0);
    }
    if (settle) {
        /* It can be the same operation behind flags that its block did not
         * know, which the blocks of a ring would hand on for ever. */
        tcg_out_label(s, settle, s->code_ptr);
        tcg_out_modrm_offset(s, OPC_ARITH_EbIb, ARITH_CMP, TCG_AREG0,
                             offsetof(CPUX86State, cc_op) + 1);
        tcg_out8(s, link.input_cc);
        tcg_out_jxx(s, JCC_JNE, normal, 0);
        tcg_out_mov(s, TCG_TYPE_PTR, tcg_target_call_iarg_regs[0], TCG_AREG0);
        tcg_out_call(s, (tcg_insn_unit *)x86_settle_flags);
        tcg_out_jxx(s, JCC_JMP, settled, 0);
    }
    tcg_out_label(s, normal, s->code_ptr);
    return true;
}
