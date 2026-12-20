/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Lower guarded x86 countdown loops in the x86-64 TCG backend.
 * Copyright (c) 2026 NeverD contributors
 */
#include "scalar-loop.h"

/* Lower typed operands with the ordinary backend encoders. No guest register
 * number is used as a host register, including for the stack and frame. */
static void tcg_out_loop_op(TCGContext *s, const X86ScalarInsn *op,
                            const TCGReg *regs, TCGReg dst, bool carry,
                            TCGReg base, int index, unsigned scale,
                            target_ulong base_disp)
{
    int w = op->wide ? P_REXW : 0;
    static const int arithmetic[] = {
        [SC_ADD] = ARITH_ADD, [SC_SUB] = ARITH_SUB, [SC_CMP] = ARITH_CMP,
        [SC_OR] = ARITH_OR,   [SC_AND] = ARITH_AND, [SC_XOR] = ARITH_XOR,
    };
    int arith;

    switch (op->op) {
    case SC_LEA:
        tcg_out_modrm_sib_offset(s, OPC_LEA | w, dst, regs[op->src],
                                 op->indexed ? (int)regs[op->index] : -1,
                                 op->scale, (int32_t)op->value);
        return;
    case SC_TABLE_IMM:
        tcg_out_modrm_sib_offset(s, OPC_ARITH_EvIb | w,
                                 arithmetic[op->arithmetic], base, index,
                                 scale, op->value - base_disp);
        tcg_out8(s, op->imm8);
        return;
    case SC_LOAD8:
    case SC_LOAD16:
    case SC_LOAD:
    case SC_STORE:
    case SC_ALU_LOAD:
    case SC_ALU_STORE: {
        int opc;
        if (op->op == SC_ALU_LOAD || op->op == SC_ALU_STORE) {
            int base = op->op == SC_ALU_LOAD ? OPC_ARITH_GvEv : OPC_ARITH_EvGv;
            opc = base | (arithmetic[op->arithmetic] << 3) | w;
        } else {
            opc = op->op == SC_LOAD8 ? OPC_MOVZBL :
                  op->op == SC_LOAD16 ? OPC_MOVZWL :
                  op->op == SC_LOAD ? OPC_MOVL_GvEv | w : OPC_MOVL_EvGv | w;
        }
        tcg_out_modrm_sib_offset(s, opc, dst, base, index, scale,
                                 op->value - base_disp);
        break;
    }
    case SC_BSWAP:
        if (w) {
            tcg_out_bswap64(s, dst);
        } else {
            tcg_out_bswap32(s, dst);
        }
        return;
    case SC_CMOV:
        tcg_out_modrm(s, OPC_CMOVCC | w | op->condition, dst, regs[op->src]);
        return;
    case SC_MOV:
        if (op->immediate) {
            tcg_out_movi(s, w ? TCG_TYPE_I64 : TCG_TYPE_I32, dst, op->value);
        } else if (!w) {
            tcg_out_ext32u(s, dst, regs[op->src]);
        } else {
            tcg_out_mov(s, TCG_TYPE_I64, dst, regs[op->src]);
        }
        return;
    case SC_IMUL:
        if (!op->immediate) {
            tcg_out_modrm(s, OPC_IMUL_GvEv | w, dst, regs[op->src]);
        } else if (!carry && (op->value == 2 || op->value == 3 ||
                              op->value == 5 || op->value == 9)) {
            /* x * (1 + 2^k) is one scaled address calculation if the
             * signed overflow flag is dead at the next carry producer. */
            TCGReg src = regs[op->src];
            tcg_out_modrm_sib_offset(s, OPC_LEA | w, dst, src, src,
                                     ctz32(op->value - 1), 0);
        } else if ((int64_t)op->value == (int8_t)op->value) {
            tcg_out_modrm(s, OPC_IMUL_GvEvIb | w, dst, regs[op->src]);
            tcg_out8(s, op->value);
        } else {
            tcg_out_modrm(s, OPC_IMUL_GvEvIz | w, dst, regs[op->src]);
            tcg_out32(s, op->value);
        }
        break;
    case SC_ADC:
    case SC_SBB:
        tgen_arithi(s, w | (op->op == SC_ADC ? ARITH_ADC : ARITH_SBB),
                    dst, op->value, 1);
        return;
    case SC_SHL:
    case SC_SHR:
    case SC_SAR: {
        int shift = op->op == SC_SHL ? SHIFT_SHL :
                    op->op == SC_SHR ? SHIFT_SHR : SHIFT_SAR;
        tcg_out_shifti(s, w | shift, dst, op->value & (op->wide ? 63 : 31));
        break;
    }
    case SC_INC:
    case SC_DEC:
        tgen_arithi(s, w | (op->op == SC_INC ? ARITH_ADD : ARITH_SUB), dst, 1,
                    0);
        return;
    case SC_ROL:
    case SC_ROR:
        if (have_bmi2 && !carry) {
            tcg_out_vex_modrm(s, OPC_RORX | w, dst, 0, dst);
            tcg_out8(s, (op->op == SC_ROR ? op->value : -op->value) &
                            (op->wide ? 63 : 31));
        } else {
            tcg_out_shifti(s, w | (op->op == SC_ROL ? SHIFT_ROL : SHIFT_ROR),
                           dst, op->value & (op->wide ? 63 : 31));
        }
        break;
    case SC_TEST:
    case SC_TEST_BYTE:
        /* TEST only clears the live carry, already initialized to zero. */
        return;
    case SC_ADD:
    case SC_SUB:
    case SC_XOR:
    case SC_AND:
    case SC_OR:
    case SC_CMP:
        arith = arithmetic[op->op];
        if (op->immediate) {
            tgen_arithi(s, w | arith, dst, op->value, carry);
        } else {
            tgen_arithr(s, w | arith, dst, regs[op->src]);
        }
        /* A constant AND can become zero-extension without setting flags. */
        if (arith == ARITH_AND || arith == ARITH_OR || arith == ARITH_XOR) {
            return;
        }
        break;
    default:
        g_assert_not_reached();
    }
    if (carry) {
        tcg_out_modrm(s, OPC_SETCC | JCC_JB, 0, TCG_REG_EDX);
    }
}

/* Evaluate the optional register update in a scratch register, then test
 * the unmodified inputs. A full-width selection preserves the high half of
 * a skipped 32-bit destination, even when the guest writes it on one arm. */
static void tcg_out_loop_select(TCGContext *s, const X86ScalarLoop *loop,
                                const TCGReg *regs, TCGReg tmp)
{
    const X86ScalarInsn *branch = &loop->ops[loop->select];
    const X86ScalarInsn *test = branch - 1, *op = branch + 1;
    TCGReg dst = regs[op->dst], lhs = regs[test->dst];
    int w = test->wide ? P_REXW : 0;
    /* A taken branch skips the operation. Invert just the low bit of
     * the four-bit condition validated by the decoder. */
    int update = branch->condition ^ 1;

    tcg_out_mov(s, TCG_TYPE_I64, tmp, dst);
    tcg_out_loop_op(s, op, regs, tmp, false, TCG_REG_RAX, -1, 0, op->value);
    if (test->op == SC_CMP) {
        if (test->immediate) {
            tgen_arithi(s, ARITH_CMP | w, lhs, test->value, 0);
        } else {
            tgen_arithr(s, ARITH_CMP | w, lhs, regs[test->src]);
        }
    } else if (test->op == SC_TEST_BYTE) {
        /* SF must come from bit seven, including for a signed branch. */
        tcg_out_modrm(s, OPC_GRP3_Eb, EXT3_TEST, lhs);
        tcg_out8(s, test->value);
    } else if (test->immediate) {
        tcg_out_modrm(s, OPC_GRP3_Ev | w, EXT3_TEST, lhs);
        tcg_out32(s, test->value);
    } else {
        tcg_out_modrm(s, OPC_TESTL | w, lhs, regs[test->src]);
    }
    tcg_out_modrm(s, OPC_CMOVCC | P_REXW | update, dst, tmp);
}

static void tcg_out_loop_limit(TCGContext *s, const X86ScalarInsn *limit,
                               TCGReg reg)
{
    TCGType width = limit->wide ? TCG_TYPE_I64 : TCG_TYPE_I32;
    if (limit->immediate) {
        tcg_out_movi(s, width, reg, limit->value);
    } else {
        tcg_out_ld(s, width, reg, TCG_AREG0,
                   offsetof(CPUX86State, regs[limit->src]));
    }
}

static void tcg_out_loop_distance(TCGContext *s, const X86ScalarLoop *loop,
                                  TCGReg distance, TCGReg count)
{
    int w = loop->limit->wide ? P_REXW : 0;
    tcg_out_loop_limit(s, loop->limit, distance);
    if (loop->bias) {
        tcg_out_modrm_offset(s, OPC_ARITH_GvEv | (ARITH_SUB << 3) | w,
                             distance, TCG_AREG0,
                             offsetof(CPUX86State, regs[loop->bias->src]));
    }
    tgen_arithr(s, w | ARITH_SUB, distance, count);
}

/* Form the guest address in the ABI argument registers before borrowing a
 * host pointer. The helper must decline on any non-resident or slow page. */
static void tcg_out_loop_guard(TCGContext *s, TranslationBlock *tb,
                               const X86ScalarInsn *mem, unsigned access,
                               int output_end, bool zext, TCGLabel *normal)
{
    TCGReg addr = tcg_target_call_iarg_regs[2];
    TCGReg flags = tcg_target_call_iarg_regs[3];
    bool code64 = tb->flags & HF_CS64_MASK;
    TCGType type = code64 ? TCG_TYPE_I64 : TCG_TYPE_I32;

    tcg_out_mov(s, TCG_TYPE_PTR, tcg_target_call_iarg_regs[0], TCG_AREG0);
    tcg_out_movi(s, TCG_TYPE_PTR, tcg_target_call_iarg_regs[1], (uintptr_t)tb);
    if (mem) {
        tcg_out_ld(s, type, addr, TCG_AREG0,
                   offsetof(CPUX86State, regs[mem->src]));
        if (mem->indexed) {
            tcg_out_ld(s, zext ? TCG_TYPE_I32 : type, flags, TCG_AREG0,
                       offsetof(CPUX86State, regs[mem->index]));
            if (zext) {
                /* A dword cursor wrapping in long mode would restart at
                 * the guest base. No single page can hold more than
                 * TARGET_PAGE_SIZE increments, even with scale zero. */
                tgen_arithi(s, ARITH_CMP, flags, -(int)TARGET_PAGE_SIZE, 0);
                tcg_out_jxx(s, JCC_JAE, normal, 0);
            }
        }
        tcg_out_modrm_sib_offset(s, OPC_LEA | (code64 ? P_REXW : 0), addr, addr,
                                 mem->indexed ? (int)flags : -1, mem->scale,
                                 (int32_t)mem->value);
        if (output_end >= 0) {
            /* The guest page offset need not equal the host offset. */
            tcg_out_mov(s, TCG_TYPE_I32, output_end, addr);
            tgen_arithi(s, ARITH_AND, output_end, TARGET_PAGE_SIZE - 1, 0);
        }
    } else {
        tcg_out_movi(s, TCG_TYPE_I32, addr, 0);
    }
    tcg_out_movi(s, TCG_TYPE_I32, flags, access);
    tcg_out_call(s, (tcg_insn_unit *)x86_loop_enter);
    tcg_out_brcond64(s, TCG_COND_EQ, TCG_REG_RAX, 0, 1, normal, 0);
}

/* Compute the invariant part of the address relative to the first
 * validated page. A moving base contributes only its displacement here. */
static void tcg_out_loop_bias(TCGContext *s, const X86ScalarInsn *mem, int w)
{
    TCGType type = w ? TCG_TYPE_I64 : TCG_TYPE_I32;
    if (mem->indexed) {
        tcg_out_ld(s, type, TCG_REG_R11, TCG_AREG0,
                   offsetof(CPUX86State, regs[mem->src]));
        if (mem->value) {
            tgen_arithi(s, ARITH_ADD | w, TCG_REG_R11, mem->value, 0);
        }
    } else {
        tcg_out_movi(s, type, TCG_REG_R11, mem->value);
    }
    tcg_out_modrm_offset(s, OPC_ARITH_GvEv | (ARITH_SUB << 3) | w,
                         TCG_REG_R11, TCG_AREG0,
                         offsetof(X86CPU, loop_window_start) -
                         offsetof(X86CPU, env));
}

/* Use only volatile vector registers on both x86-64 ABIs. Legacy SSE2
 * is part of the host baseline and leaves the guest's upper lanes intact. */
#define LOOP_XMM_COUNT 6

static void tcg_out_loop_packed(TCGContext *s, const X86ScalarInsn *op,
                                const TCGReg *vectors)
{
    static const int opcode[] = {
        [PACKED_PADDB] = OPC_PADDB, [PACKED_PADDW] = OPC_PADDW,
        [PACKED_PADDD] = OPC_PADDD, [PACKED_PADDQ] = OPC_PADDQ,
        [PACKED_PSUBB] = OPC_PSUBB, [PACKED_PSUBW] = OPC_PSUBW,
        [PACKED_PSUBD] = OPC_PSUBD, [PACKED_PSUBQ] = OPC_PSUBQ,
        [PACKED_PAND] = OPC_PAND, [PACKED_PANDN] = OPC_PANDN,
        [PACKED_POR] = OPC_POR, [PACKED_PXOR] = OPC_PXOR,
        [PACKED_PMULLW] = OPC_PMULLW, [PACKED_PCMPEQB] = OPC_PCMPEQB,
        [PACKED_PCMPEQW] = OPC_PCMPEQW, [PACKED_PCMPEQD] = OPC_PCMPEQD,
        [PACKED_PCMPGTB] = OPC_PCMPGTB, [PACKED_PCMPGTW] = OPC_PCMPGTW,
        [PACKED_PCMPGTD] = OPC_PCMPGTD, [PACKED_PADDSB] = OPC_PADDSB,
        [PACKED_PADDSW] = OPC_PADDSW, [PACKED_PADDUB] = OPC_PADDUB,
        [PACKED_PADDUW] = OPC_PADDUW, [PACKED_PSUBSB] = OPC_PSUBSB,
        [PACKED_PSUBSW] = OPC_PSUBSW, [PACKED_PSUBUB] = OPC_PSUBUB,
        [PACKED_PSUBUW] = OPC_PSUBUW,
    };
    tcg_out_modrm(s, opcode[op->value], vectors[op->dst], vectors[op->src]);
}

/* Charge exactly the completed iterations, including on an asynchronous
 * stop. The original register is still in the CPU state until the spill. */
static void tcg_out_loop_account(TCGContext *s, const X86ScalarInsn *latch,
                                 TCGReg count, unsigned cost, unsigned shift)
{
    int w = latch->wide ? P_REXW : 0;
    tcg_out_ld(s, w ? TCG_TYPE_I64 : TCG_TYPE_I32, TCG_REG_RAX, TCG_AREG0,
               offsetof(CPUX86State, regs[latch->dst]));
    tgen_arithr(s, ARITH_SUB | w, TCG_REG_RAX, count);
    if (latch->op == SC_INC || latch->op == SC_ADD) {
        tcg_out_modrm(s, OPC_GRP3_Ev | w, EXT3_NEG, TCG_REG_RAX);
    }
    if (shift) {
        tcg_out_shifti(s, w | SHIFT_SHR, TCG_REG_RAX, shift);
    }
    tcg_out_modrm(s, OPC_IMUL_GvEvIb | P_REXW, TCG_REG_RAX, TCG_REG_RAX);
    tcg_out8(s, cost);
    tcg_out_ld(s, TCG_TYPE_PTR, TCG_REG_RSI, TCG_AREG0,
               offsetof(CPUX86State, uc));
    tcg_out_modrm_offset(s, OPC_ADD_GvEv | P_REXW, TCG_REG_RAX, TCG_REG_RSI,
                         offsetof(uc_engine, emu_counter));
    tcg_out_st(s, TCG_TYPE_I64, TCG_REG_RAX, TCG_REG_RSI,
               offsetof(uc_engine, emu_counter));
}

/* Materialize only the live carry bit for a following INC or DEC.
 * An ADD carried iff the result is below its addend. Reversing a SUB
 * with ADD sets CF exactly when the original subtraction borrowed. */
static void tcg_out_link_carry(TCGContext *s, CCOp cc)
{
    if (cc == CC_OP_LOGICL || cc == CC_OP_LOGICQ) {
        tcg_out_movi(s, TCG_TYPE_I32, TCG_REG_RDX, 0);
        return;
    }
    bool wide = cc == CC_OP_ADDQ || cc == CC_OP_SUBQ;
    int op = cc == CC_OP_ADDL || cc == CC_OP_ADDQ ? ARITH_CMP : ARITH_ADD;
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
    TCGLabel *normal;
    unsigned used, body;
    bool compact;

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
     * target test, 7 for CC_DST, 8 for the aligned jump, 7 for EIP,
     * 10 for the TB pointer and 6 for the return branch. Writing a
     * different CC tag needs a further 10 bytes. */
    enum {
        MaxOp = 10, MaxGpr = 4, MaxTail = 9 + 3 + 9 + 7 + 8 + 7 + 10 + 6
    };
    QEMU_BUILD_BUG_ON(offsetof(CPUX86State, regs[CPU_NB_REGS - 1]) > INT8_MAX);
    QEMU_BUILD_BUG_ON(CC_OP_DECQ > INT8_MAX);
    QEMU_BUILD_BUG_ON(X86_LOOP_MAX_INSNS * MaxOp +
                      2 * ARRAY_SIZE(available) * MaxGpr + 192 > TCG_HIGHWATER);
    body = link.count * MaxOp +
           (ctpop32(link.read) + ctpop32(link.written)) * MaxGpr;
    compact = !link.write_source &&
              body + MaxTail + (link.input_cc != link.cc ? 10 : 0) <= INT8_MAX;
    normal = gen_new_label(s);
    tcg_out_modrm_offset(s, OPC_ARITH_EvIb, ARITH_CMP, TCG_AREG0, decr);
    tcg_out8(s, 0);
    tcg_out_jxx(s, JCC_JS, normal, 0);

    tcg_out_ld(s, TCG_TYPE_PTR, TCG_REG_RAX, TCG_AREG0,
               offsetof(CPUX86State, uc));
    QEMU_BUILD_BUG_ON(offsetof(uc_engine, active_hook_entries) !=
                      offsetof(uc_engine, nested_level) + sizeof(uint32_t));
    /* Test the live level, exit policy and hook count together. */
    tcg_out_modrm_offset(s, OPC_ARITH_EvIb | P_REXW, ARITH_CMP, TCG_REG_RAX,
                         offsetof(uc_engine, nested_level));
    tcg_out8(s, 1);
    tcg_out_jxx(s, JCC_JNE, normal, 0);

    /* The selected exit was outside this block at translation.
     * Only enter while it remains on the same side. */
    bool after = s->uc->exits[0] >= tb->pc + tb->size;
    uint64_t bound = after ? tb->pc + tb->size : tb->pc;
    if ((int64_t)bound == (int32_t)bound) {
        tcg_out_modrm_offset(s, OPC_ARITH_EvIz | P_REXW, ARITH_CMP, TCG_REG_RAX,
                             offsetof(uc_engine, exits));
        tcg_out32(s, bound);
        tcg_out_jxx(s, after ? JCC_JB : JCC_JAE, normal, compact);
    } else {
        tcg_out_movi(s, TCG_TYPE_I64, TCG_REG_RDX, bound);
        tcg_out_modrm_offset(s, OPC_CMP_GvEv | P_REXW, TCG_REG_RDX, TCG_REG_RAX,
                             offsetof(uc_engine, exits));
        tcg_out_jxx(s, after ? JCC_JA : JCC_JBE, normal, compact);
    }

    /* A full flag producer in this block kills the incoming flags. */
    if (link.input_cc != CC_OP_DYNAMIC) {
        tcg_out_modrm_offset(s, OPC_ARITH_EvIb, ARITH_CMP, TCG_AREG0,
                             offsetof(CPUX86State, cc_op));
        tcg_out8(s, link.input_cc);
        tcg_out_jxx(s, JCC_JNE, normal, compact);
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
    tcg_out_jxx(s, JCC_JNE, normal, compact);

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
    tcg_out_st(s, TCG_TYPE_I64, regs[link.target], TCG_AREG0,
               offsetof(CPUX86State, eip));
    tcg_out_direct_jump(s, 0);
    set_jmp_reset_offset(s, 0);
    tcg_out_movi(s, TCG_TYPE_PTR, TCG_REG_RAX, (uintptr_t)tb);
    tcg_out_branch(s, 0, s->tb_ret_addr);
    tcg_out_label(s, normal, s->code_ptr);
    return true;
}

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
    tb->x86_loop_size = loop->extent;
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

static void tcg_out_tb_prefix(TCGContext *s, TranslationBlock *tb)
{
    static const TCGReg available[] = {
        TCG_REG_RCX, TCG_REG_RBX, TCG_REG_RDI, TCG_REG_R8,  TCG_REG_R9,
        TCG_REG_R10, TCG_REG_R12, TCG_REG_R13, TCG_REG_R14, TCG_REG_R15,
    };
    const int decr = (int)offsetof(ArchCPU, neg.icount_decr.u32) -
                     (int)offsetof(ArchCPU, env);
    TCGReg regs[CPU_NB_REGS], vectors[CPU_NB_REGS];
    X86ScalarLoop loop;
    unsigned assigned = 0, nvec = 0;

    /* At most one host operation per body instruction, two register transfers
     * per guest register, plus the guards, flag save and back edge. */
    QEMU_BUILD_BUG_ON(X86_LOOP_MAX_INSNS > 32);
    QEMU_BUILD_BUG_ON(X86_LOOP_MAX_INSNS * 16 + ARRAY_SIZE(available) * 16 +
                      LOOP_XMM_COUNT * 20 + 352 > TCG_HIGHWATER);
    if (tb->x86_register_jump && tcg_out_register_link(s, tb)) {
        return;
    }
    if (!x86_plan_loop(s->uc->cpu, tb, &loop)) {
        return;
    }
    if (loop.run.steps) {
        tcg_out_countdown_run(s, tb, &loop);
        return;
    }
    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if (loop.used & (1u << r)) {
            if (assigned == ARRAY_SIZE(available)) {
                return;
            }
            regs[r] = available[assigned++];
        }
        if (loop.vectors & (1u << r)) {
            if (nvec == LOOP_XMM_COUNT) {
                return;
            }
            vectors[r] = TCG_REG_XMM0 + nvec++;
        }
    }
    unsigned extra = loop.output_updates ? 2 : !!(loop.select || loop.table_ops);
    if (assigned + extra > ARRAY_SIZE(available)) {
        return;
    }
    bool counted = tb_cflags(tb) & CF_UC_COUNT;
    TCGReg counter_bias = TCG_REG_R11;
    if (counted && !loop.limit && (loop.access & X86_LOOP_INDEXED)) {
        /* R11 holds the address bias for the entire checked window. */
        if (assigned == ARRAY_SIZE(available)) {
            return;
        }
        counter_bias = available[assigned];
    }
    /* The accounting IMUL uses a signed byte, including CALL and RET. */
    QEMU_BUILD_BUG_ON(X86_LOOP_MAX_INSNS + 2 > INT8_MAX);
    tb->x86_loop_size = loop.extent;
    tb->x86_loop_before = loop.before;
    tb->x86_loop_icount = counted ? loop.icount : 0;
    const X86ScalarInsn *latch = &loop.ops[loop.body];
    TCGReg count = regs[latch->dst];
    TCGType width = latch->wide ? TCG_TYPE_I64 : TCG_TYPE_I32;
    int w = latch->wide ? P_REXW : 0;
    TCGLabel *normal = gen_new_label(s);
    TCGLabel *body = gen_new_label(s);
    TCGLabel *spill = gen_new_label(s);

    tcg_out_ld(s, width, count, TCG_AREG0,
               offsetof(CPUX86State, regs[latch->dst]));
    int advance = loop.limit ? ARITH_ADD : ARITH_SUB;
    unsigned stride = 1u << loop.stride_shift;
    TCGReg trips = count;
    if (loop.limit) {
        trips = TCG_REG_RAX;
        tcg_out_loop_distance(s, &loop, trips, count);
        /* Only JNZ can take a modular distance across the boundary.
         * SUB also gives the signed or unsigned comparison for free. */
        if (loop.stride_shift) {
            /* JNE cannot reach a limit off the counter's stride. */
            tcg_out_modrm(s, OPC_GRP3_Ev | w, EXT3_TEST, trips);
            tcg_out32(s, stride - 1);
            tcg_out_jxx(s, JCC_JNE, normal, 0);
            tcg_out_shifti(s, w | SHIFT_SHR, trips, loop.stride_shift);
        } else if (loop.condition == X86_CONDITION_B) {
            tcg_out_jxx(s, JCC_JBE, normal, 0);
        } else if (loop.condition == X86_CONDITION_L) {
            tcg_out_jxx(s, JCC_JLE, normal, 0);
        }
    }
    tgen_arithi(s, w | ARITH_CMP, trips, X86_LOOP_MIN_TRIPS, 0);
    tcg_out_jxx(s, loop.condition == X86_CONDITION_G ? JCC_JL : JCC_JB,
                normal, 0);
    if ((!loop.reads_counter || loop.limit) && !counted) {
        tgen_arithi(s, w | ARITH_CMP, trips, INT32_MAX, 0);
        tcg_out_jxx(s, JCC_JA, normal, 0);
    }
    /* A memory guard uses both the address argument and the pointer
     * result. Exchange the trip count through per-CPU scratch instead. */
    const int trip_offset = (int)offsetof(X86CPU, loop_trips) -
                            (int)offsetof(X86CPU, env);
    if (counted) {
        tcg_out_st(s, TCG_TYPE_I64, trips, TCG_AREG0, trip_offset);
    }
    /* Both trailing GPRs are nonvolatile on both x86-64 ABIs. Retain
     * the second pointer and optional bound only for this invocation. */
    const TCGReg table = available[ARRAY_SIZE(available) - 1];
    const TCGReg end = available[ARRAY_SIZE(available) - 2];
    if (loop.table_ops) {
        tcg_out_loop_guard(s, tb, &loop.table, loop.table_access,
                           loop.output_updates ? (int)end : -1,
                           loop.output_zext, normal);
        tcg_out_mov(s, TCG_TYPE_PTR, table, TCG_REG_RAX);
        if (loop.output_updates) {
            unsigned span = loop.table_access >> X86_LOOP_WIDTH_SHIFT;
            tgen_arithr(s, ARITH_SUB | P_REXW, TCG_REG_RAX, end);
            tcg_out_modrm_offset(s, OPC_LEA | P_REXW, end, TCG_REG_RAX,
                                 TARGET_PAGE_SIZE - span);
        }
    }
    tcg_out_loop_guard(s, tb, loop.memory, loop.access, -1, false, normal);

    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if (loop.used & (1u << r)) {
            tcg_out_ld(s, TCG_TYPE_I64, regs[r], TCG_AREG0,
                       offsetof(CPUX86State, regs[r]));
        }
        if (loop.vectors & (1u << r)) {
            tcg_out_modrm_offset(s, OPC_MOVDQU_VxWx, vectors[r], TCG_AREG0,
                                 offsetof(CPUX86State, xmm_regs[r]));
        }
    }
    const X86ScalarInsn *mem = loop.memory;
    int addr_w = tb->flags & HF_CS64_MASK ? P_REXW : 0;
    int index = -1;
    unsigned scale = 0;
    if (loop.access & X86_LOOP_STACK) {
        /* The guard proved that the stack is private and no operation
         * touches the return slot. Its value is invariant across trips. */
        unsigned frame = loop.access >> X86_LOOP_WIDTH_SHIFT;
        tcg_out_movi(s, addr_w ? TCG_TYPE_I64 : TCG_TYPE_I32,
                     TCG_REG_R11, tb->pc + tb->size);
        tcg_out_modrm_offset(s, OPC_MOVL_EvGv | addr_w, TCG_REG_R11,
                             TCG_REG_RAX, frame - (addr_w ? 8 : 4));
    }
    if (loop.access & X86_LOOP_INDEXED) {
        index = regs[mem->indexed ? mem->index : mem->src];
        scale = mem->indexed ? mem->scale : 0;
        tcg_out_loop_bias(s, mem, addr_w);
        if (addr_w) {
            /* The checked offset and the host address use identical
             * 64-bit arithmetic. Fold the invariant bias into the host
             * base so the load need not wait for the guard's LEA. A
             * 32-bit guest must retain the zero-extended checked offset. */
            tgen_arithr(s, ARITH_ADD | P_REXW, TCG_REG_RAX, TCG_REG_R11);
        }
    }
    if (loop.access & X86_LOOP_KEEP_CARRY) {
        tcg_out_ld(s, TCG_TYPE_I32, TCG_REG_EDX, TCG_AREG0,
                   offsetof(X86CPU, loop_carry) - offsetof(X86CPU, env));
    } else if (!loop.limit) {
        tcg_out_movi(s, TCG_TYPE_I32, TCG_REG_EDX, latch->op == SC_SUB);
    }
    if (counted) {
        /* RSI becomes the checked offset only after the loop starts. */
        tcg_out_ld(s, TCG_TYPE_I32, TCG_REG_RSI, TCG_AREG0, trip_offset);
    }
    if (loop.limit) {
        /* CMP defines carry. Use the free register for the remaining
         * trips so the guest counter can be read anywhere in the body. */
        if (counted) {
            tcg_out_mov(s, TCG_TYPE_I32, TCG_REG_EDX, TCG_REG_ESI);
        } else {
            tcg_out_loop_distance(s, &loop, TCG_REG_RDX, count);
            if (loop.stride_shift) {
                tcg_out_shifti(s, w | SHIFT_SHR, TCG_REG_RDX,
                               loop.stride_shift);
            }
            tgen_arithi(s, w | ARITH_SUB, TCG_REG_RDX, 1, 0);
        }
    } else if (counted) {
        /* Save the counter value at the budget boundary, or use it as
         * a bias when the body does not read the counter. */
        tcg_out_mov(s, width, counter_bias, count);
        tgen_arithr(s, ARITH_SUB | w, counter_bias, TCG_REG_RSI);
        if (!loop.reads_counter) {
            tcg_out_mov(s, width, count, TCG_REG_RSI);
        }
    } else if (!loop.reads_counter) {
        tgen_arithi(s, w | ARITH_SUB, count, 1, 0);
    }
    /* An immediate ADD or SUB can recover carry by undoing the operation
     * on the spilled result. Avoid materializing it on every iteration. */
    const X86ScalarInsn *last = &loop.ops[loop.body - 1];
    bool recover = loop.carry == (int)loop.body - 1 && last->immediate &&
                   (last->op == SC_ADD || last->op == SC_SUB);
    /* Align short bodies to a host instruction fetch boundary. */
    unsigned padding = -(uintptr_t)s->code_ptr & 31;
    memset(s->code_ptr, 0x90, padding);
    s->code_ptr += padding;
    tcg_out_label(s, body, s->code_ptr);
    if (index >= 0) {
        /* On leaving the checked range, spill the preceding iteration
         * and retry through the normal TB. */
        tcg_out_modrm_sib_offset(s, OPC_LEA | addr_w, TCG_REG_RSI, TCG_REG_R11,
                                 index, scale, 0);
        tcg_out_modrm_offset(s, OPC_CMP_GvEv | addr_w, TCG_REG_RSI, TCG_AREG0,
                             offsetof(X86CPU, loop_window_limit) -
                             offsetof(X86CPU, env));
        tcg_out_jxx(s, JCC_JA, spill, 0);
        if (!addr_w) {
            index = TCG_REG_RSI;
            scale = 0;
        }
    }
    if (loop.output_updates) {
        tgen_arithr(s, ARITH_CMP | P_REXW, table, end);
        tcg_out_jxx(s, JCC_JA, spill, 0);
    }
    TCGLabel *join = NULL;
    for (unsigned i = 0; i < loop.body; ++i) {
        if (loop.joins & (1u << i)) {
            tcg_out_label(s, join, s->code_ptr);
            join = NULL;
        }
        if (loop.ops[i].op == SC_JCC) {
            join = gen_new_label(s);
            tcg_out_jxx(s, loop.ops[i].condition, join, 0);
        } else if (loop.select == i + 1) {
            tcg_out_loop_select(s, &loop, regs, available[assigned]);
            i += 2;
        } else if (loop.ops[i].op == SC_PUSH || loop.ops[i].op == SC_POP) {
            const X86ScalarInsn *op = &loop.ops[i];
            int mov = op->op == SC_PUSH ? OPC_MOVL_EvGv : OPC_MOVL_GvEv;
            unsigned frame = loop.access >> X86_LOOP_WIDTH_SHIFT;
            tcg_out_modrm_offset(s, mov | addr_w, regs[op->dst], TCG_REG_RAX,
                                 frame - op->value);
        } else if (loop.ops[i].op == SC_PACKED) {
            tcg_out_loop_packed(s, &loop.ops[i], vectors);
        } else if (loop.table_ops & (1u << i)) {
            const X86ScalarInsn *op = &loop.ops[i];
            TCGReg dst = op->op == SC_TABLE_IMM ? TCG_REG_RAX : regs[op->dst];
            if (loop.output_updates) {
                tcg_out_loop_op(s, op, regs, dst, false, table, -1, 0,
                                op->value);
                tgen_arithi(s, ARITH_ADD | P_REXW, table, 1 << op->scale, 1);
            } else {
                tcg_out_loop_op(s, op, regs, dst, false, table, regs[op->index],
                                op->scale, loop.table.value);
            }
        } else {
            tcg_out_loop_op(s, &loop.ops[i], regs, regs[loop.ops[i].dst],
                            !recover && loop.carry == (int)i, TCG_REG_RAX,
                            index, scale, mem ? mem->value : 0);
        }
    }
    if (join) {
        tcg_debug_assert(loop.joins & (1u << loop.body));
        tcg_out_label(s, join, s->code_ptr);
    }
    /* Leave the last trip to the normal TB. Poll at each back edge even
     * when a timeout or uc_emu_stop arrives after the entry guard.
     * Use ADD/SUB for full host flag writes on both counters.
     * Any required guest carry is already saved or recoverable. */
    tgen_arithi(s, w | advance, count, stride, 1);
    if (loop.reads_counter && !loop.limit) {
        if (counted) {
            tgen_arithr(s, w | ARITH_CMP, count, counter_bias);
        } else {
            tgen_arithi(s, w | ARITH_CMP, count, 1, 0);
        }
        tcg_out_jxx(s, JCC_JE, spill, 1);
        tcg_out_modrm_offset(s, OPC_ARITH_EvIb, ARITH_CMP, TCG_AREG0, decr);
        tcg_out8(s, 0);
        tcg_out_jxx(s, JCC_JNS, body, 0);
    } else {
        /* With the last trip reserved and count <= INT32_MAX, one unsigned
         * comparison tests both for zero remaining trips and for the sign
         * bit set by cpu_exit. A nonzero low half can only exit earlier. */
        TCGReg left = count;
        if (loop.limit) {
            left = TCG_REG_EDX;
            tgen_arithi(s, ARITH_SUB, left, 1, 1);
        }
        tcg_out_modrm_offset(s, OPC_CMP_GvEv, left, TCG_AREG0, decr);
        tcg_out_jxx(s, JCC_JA, body, 0);
    }

    tcg_out_label(s, spill, s->code_ptr);
    if (counted) {
        if (!loop.reads_counter) {
            tgen_arithr(s, w | ARITH_ADD, count, counter_bias);
        }
        tcg_out_loop_account(s, latch, count, tb->x86_loop_icount,
                             loop.stride_shift);
    } else if (!loop.reads_counter) {
        tgen_arithi(s, w | ARITH_ADD, count, 1, 0);
    }
    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if (loop.written & (1u << r)) {
            tcg_out_st(s, TCG_TYPE_I64, regs[r], TCG_AREG0,
                       offsetof(CPUX86State, regs[r]));
        }
        if (loop.vector_writes & (1u << r)) {
            tcg_out_modrm_offset(s, OPC_MOVDQU_WxVx, vectors[r], TCG_AREG0,
                                 offsetof(CPUX86State, xmm_regs[r]));
        }
    }
    if (recover) {
        int undo = last->op == SC_ADD ? ARITH_SUB : ARITH_ADD;
        tgen_arithi(s, undo | (last->wide ? P_REXW : 0), regs[last->dst],
                    last->value, 1);
        tcg_out_modrm(s, OPC_SETCC | JCC_JB, 0, TCG_REG_EDX);
    }
    /* Entry may observe cancellation before the remaining trip. Restore
     * the lazy state of the last completed counter update or compare. */
    TCGReg cc_src = loop.reversed ? count : TCG_REG_RDX;
    TCGReg cc_dst = loop.reversed ? TCG_REG_RDX : count;
    if (loop.limit) {
        if (loop.bias) {
            cc_dst = regs[loop.bias->dst];
        }
        tcg_out_loop_limit(s, loop.limit, TCG_REG_RDX);
        tgen_arithr(s, w | ARITH_SUB, cc_dst, cc_src);
    }
    CCOp cc = latch->op == SC_DEC ? (w ? CC_OP_DECQ : CC_OP_DECL)
                                  : (w ? CC_OP_SUBQ : CC_OP_SUBL);
    tcg_out_st(s, TCG_TYPE_I64, cc_src, TCG_AREG0,
               offsetof(CPUX86State, cc_src));
    tcg_out_st(s, TCG_TYPE_I64, cc_dst, TCG_AREG0,
               offsetof(CPUX86State, cc_dst));
    tcg_out_sti(s, TCG_TYPE_I32, cc, TCG_AREG0, offsetof(CPUX86State, cc_op));
    tcg_out_movi(s, TCG_TYPE_I64, TCG_REG_RAX, tb->pc);
    tcg_out_st(s, TCG_TYPE_I64, TCG_REG_RAX, TCG_AREG0,
               offsetof(CPUX86State, eip));
    tcg_out_label(s, normal, s->code_ptr);
}
