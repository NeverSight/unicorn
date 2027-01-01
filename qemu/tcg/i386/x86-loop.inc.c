/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Lower guarded x86 countdown loops in the x86-64 TCG backend.
 * Copyright (c) 2026 NeverD contributors
 */
/* Modified by NeverD contributors, 2026-12-31: CL shifts in loops. */
/* Modified by NeverD contributors, 2026-12-31: increasing loop counters. */
/* Modified by NeverD contributors, 2027-01-01: signed low-part adds. */
/* Modified by NeverD contributors, 2027-01-01: shared comparison flags. */
#include "scalar-loop.h"

/* BT of a register with a constant bit number. */
#define OPC_GRP8_EvIb (0xba | P_EXT)
#define EXT8_BT 4
/* Byte arithmetic: op r/m8,r8 plus (ARITH_FOO << 3) and its reverse two
 * above it, and the byte load. */
#define OPC_ARITH_EbGb (0x00)
#define OPC_MOVB_GvEv (0x8a)
/* NOT and NEG of a byte, INC and DEC of one, and its shifts and rotates
 * by a constant, for an operand that is memory or names its own prefix. */
#define OPC_UNARY_Eb (0xf6)
#define OPC_INCDEC_Eb (0xfe)
#define EXT4_INC 0
#define EXT4_DEC 1
#define OPC_SHIFT_EbIb (0xc0)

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
        /* TEST only clears the live carry, already initialized to zero.
         * One whose flags a CMOV or SETcc reads is tcg_out_loop_test's. */
        return;
    case SC_SETCC:
        tcg_out_modrm(s, OPC_SETCC | op->condition, 0, dst);
        return;
    case SC_LOAD8_LOW:
        tcg_out_modrm_sib_offset(s, OPC_MOVB_GvEv | P_REXB_R, dst, base, index,
                                 scale, op->value - base_disp);
        return;
    case SC_STORE8:
        tcg_out_modrm_sib_offset(s, OPC_MOVB_EvGv | P_REXB_R, dst, base, index,
                                 scale, op->value - base_disp);
        return;
    case SC_ALU_LOAD8:
    case SC_ALU_STORE8:
        arith = arithmetic[op->arithmetic];
        tcg_out_modrm_sib_offset(s,
                                 (OPC_ARITH_EbGb + (arith << 3) +
                                  (op->op == SC_ALU_LOAD8 ? 2 : 0)) |
                                     P_REXB_R,
                                 dst, base, index, scale,
                                 op->value - base_disp);
        goto byte_carry;
    case SC_ALU_IMM8:
        if (op->arithmetic == SC_MOV) {
            tcg_out_modrm_sib_offset(s, OPC_MOVB_EvIz, 0, base, index, scale,
                                     op->value - base_disp);
            tcg_out8(s, op->imm8);
            return;
        }
        arith = arithmetic[op->arithmetic];
        tcg_out_modrm_sib_offset(s, OPC_ARITH_EbIb, arith, base, index, scale,
                                 op->value - base_disp);
        tcg_out8(s, op->imm8);
        goto byte_carry;
    case SC_ALU8:
        if (op->arithmetic == SC_MOV) {
            if (op->immediate) {
                tcg_out_modrm(s, OPC_MOVB_EvIz | P_REXB_RM, 0, dst);
                tcg_out8(s, op->value);
            } else {
                tcg_out_modrm(s, OPC_MOVB_EvGv | P_REXB_R | P_REXB_RM,
                              regs[op->src], dst);
            }
            return;
        }
        arith = arithmetic[op->arithmetic];
        if (op->immediate) {
            tcg_out_modrm(s, OPC_ARITH_EbIb | P_REXB_RM, arith, dst);
            tcg_out8(s, op->value);
        } else {
            tcg_out_modrm(s,
                          (OPC_ARITH_EbGb + (arith << 3)) | P_REXB_R |
                              P_REXB_RM,
                          regs[op->src], dst);
        }
    byte_carry:
        /* AND, OR and XOR clear the carry, which starts out as zero. */
        if (arith == ARITH_AND || arith == ARITH_OR || arith == ARITH_XOR) {
            return;
        }
        break;
    case SC_ONE_MEM8:
    case SC_ONE8: {
        /* The guest's own instruction on the host's operand. */
        const bool shift = op->arithmetic >= SC_SHL &&
                           op->arithmetic <= SC_ROR;
        int opc = shift ? OPC_SHIFT_EbIb : OPC_UNARY_Eb, digit;

        switch (op->arithmetic) {
        case SC_NOT:
            digit = EXT3_NOT;
            break;
        case SC_NEG:
            digit = EXT3_NEG;
            break;
        case SC_INC:
            opc = OPC_INCDEC_Eb;
            digit = EXT4_INC;
            break;
        case SC_DEC:
            opc = OPC_INCDEC_Eb;
            digit = EXT4_DEC;
            break;
        case SC_SHL:
            digit = SHIFT_SHL;
            break;
        case SC_SHR:
            digit = SHIFT_SHR;
            break;
        case SC_SAR:
            digit = SHIFT_SAR;
            break;
        case SC_ROL:
            digit = SHIFT_ROL;
            break;
        case SC_ROR:
            digit = SHIFT_ROR;
            break;
        default:
            g_assert_not_reached();
        }
        if (op->op == SC_ONE8) {
            tcg_out_modrm(s, opc | P_REXB_RM, digit, dst);
            if (shift) {
                tcg_out8(s, op->value);
            }
        } else {
            tcg_out_modrm_sib_offset(s, opc, digit, base, index, scale,
                                     op->value - base_disp);
            if (shift) {
                tcg_out8(s, op->imm8);
            }
        }
        /* NEG and the shifts write the carry; the others leave it. */
        if (op->arithmetic != SC_NEG && !shift) {
            return;
        }
        break;
    }
    case SC_MOVZX8:
        tcg_out_ext8u(s, dst, regs[op->src]);
        return;
    case SC_MOVZX16:
        tcg_out_ext16u(s, dst, regs[op->src]);
        return;
    case SC_MOVSX8:
        tcg_out_ext8s(s, dst, regs[op->src], w);
        return;
    case SC_MOVSX16:
        tcg_out_ext16s(s, dst, regs[op->src], w);
        return;
    case SC_MOVSXD:
        tcg_out_ext32s(s, dst, regs[op->src]);
        return;
    case SC_NOT:
        tcg_out_modrm(s, OPC_GRP3_Ev | w, EXT3_NOT, dst);
        return;
    case SC_NEG:
        tcg_out_modrm(s, OPC_GRP3_Ev | w, EXT3_NEG, dst);
        break;
    case SC_SHL_CL:
    case SC_SHR_CL:
    case SC_SAR_CL:
    case SC_ROL_CL:
    case SC_ROR_CL: {
        /* The count is the guest's CL, which the prefix keeps in the
         * host's. No flag of these is ever taken: a count of zero
         * leaves them as some earlier host instruction did. */
        static const int shift[] = {
            [SC_SHL_CL - SC_SHL_CL] = SHIFT_SHL,
            [SC_SHR_CL - SC_SHL_CL] = SHIFT_SHR,
            [SC_SAR_CL - SC_SHL_CL] = SHIFT_SAR,
            [SC_ROL_CL - SC_SHL_CL] = SHIFT_ROL,
            [SC_ROR_CL - SC_SHL_CL] = SHIFT_ROR,
        };
        tcg_debug_assert(regs[R_ECX] == TCG_REG_RCX);
        tcg_out_modrm(s, OPC_SHIFT_cl | w, shift[op->op - SC_SHL_CL], dst);
        return;
    }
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

/* A TEST of registers or of a register and a constant, for the CMOV or
 * SETcc behind it. */
static void tcg_out_loop_test(TCGContext *s, const X86ScalarInsn *op,
                              const TCGReg *regs)
{
    int w = op->wide ? P_REXW : 0;

    if (op->immediate) {
        tcg_out_modrm(s, OPC_GRP3_Ev | w, EXT3_TEST, regs[op->dst]);
        tcg_out32(s, op->value);
    } else {
        tcg_out_modrm(s, OPC_TESTL | w, regs[op->src], regs[op->dst]);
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
static void tcg_out_loop_bias(TCGContext *s, const X86ScalarInsn *mem, int w,
                              int record)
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
    tcg_out_modrm_offset(s, OPC_ARITH_GvEv | (ARITH_SUB << 3) | w, TCG_REG_R11,
                         TCG_AREG0, record + offsetof(X86LoopRecord, start));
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

/* Both emitters budget for byte displacements to every GPR. MSVC C
 * does not fold an array subscript inside offsetof in a build check. */
QEMU_BUILD_BUG_ON(offsetof(CPUX86State, regs) +
                  (CPU_NB_REGS - 1) * sizeof(((CPUX86State *)0)->regs[0]) >
                  INT8_MAX);

#include "x86-link.inc.c"
#include "x86-countdown.inc.c"

/* The planner permits no flag consumer of a CL shift except for the
 * carry kept by a DEC latch. Leave that path to the ordinary shift:
 * a zero count must propagate the carry from before the instruction. */
static bool tcg_out_loop_shift(TCGContext *s, const X86ScalarLoop *loop,
                               const TCGReg *regs, unsigned *index)
{
    unsigned i = *index;
    const X86ScalarInsn *op = &loop->ops[i];
    const X86ScalarInsn *mov = NULL;
    int opc;

    /* Take a register copy as the input of the three-operand shift.
     * A copy to ECX also writes the count, so keep it separate. */
    if (op->op == SC_MOV) {
        if (op->immediate || op->dst == R_ECX || i + 1 >= loop->body ||
            (loop->joins & (1u << (i + 1)))) {
            return false;
        }
        mov = op;
        op = &loop->ops[++i];
    }
    switch (op->op) {
    case SC_SHL_CL:
        opc = OPC_SHLX;
        break;
    case SC_SHR_CL:
        opc = OPC_SHRX;
        break;
    case SC_SAR_CL:
        opc = OPC_SARX;
        break;
    default:
        return false;
    }
    if ((loop->carry_kept & (1u << i)) ||
        (mov && (mov->dst != op->dst || mov->wide != op->wide))) {
        return false;
    }

    tcg_debug_assert(regs[R_ECX] == TCG_REG_RCX);
    tcg_out_vex_modrm(s, opc | (op->wide ? P_REXW : 0), regs[op->dst],
                      regs[R_ECX], regs[mov ? mov->src : op->dst]);
    *index = i;
    return true;
}

static void tcg_out_loop_finish(TCGContext *s, TranslationBlock *tb,
                                const X86ScalarLoop *loop, const TCGReg *regs,
                                TCGReg count, TCGLabel *normal)
{
    const X86ScalarInsn *latch = &loop->ops[loop->body];
    int w = latch->wide ? P_REXW : 0;

    /* Entry may observe cancellation before the remaining trip. Restore
     * the lazy state of the last completed counter update or compare. */
    TCGReg cc_src = loop->reversed ? count : TCG_REG_RDX;
    TCGReg cc_dst = loop->reversed ? TCG_REG_RDX : count;
    if (loop->limit) {
        if (loop->bias) {
            cc_dst = regs[loop->bias->dst];
        }
        tcg_out_loop_limit(s, loop->limit, TCG_REG_RDX);
        tgen_arithr(s, w | ARITH_SUB, cc_dst, cc_src);
    }
    CCOp cc = latch->op == SC_DEC ? (w ? CC_OP_DECQ : CC_OP_DECL)
                                  : (w ? CC_OP_SUBQ : CC_OP_SUBL);
    bool flags = true;
    if (loop->flagless) {
        /* The LOOP instruction wrote no flag: they are those of the body's
         * last operation that writes any, or the ones the loop was entered
         * with, which then stay as they are. */
        flags = loop->flags_from >= 0;
        if (flags) {
            const X86ScalarInsn *from = &loop->ops[loop->flags_from];
            cc_dst = regs[from->dst];
            switch (from->op) {
            case SC_INC:
                /* with the saved carry, which is where cc_src comes from */
                cc = from->wide ? CC_OP_INCQ : CC_OP_INCL;
                break;
            case SC_DEC:
                cc = from->wide ? CC_OP_DECQ : CC_OP_DECL;
                break;
            case SC_ADD:
            case SC_SUB:
                cc = from->op == SC_ADD
                         ? (from->wide ? CC_OP_ADDQ : CC_OP_ADDL)
                         : (from->wide ? CC_OP_SUBQ : CC_OP_SUBL);
                tcg_out_movi(s, TCG_TYPE_I64, TCG_REG_RDX, from->value);
                break;
            default:
                cc = from->wide ? CC_OP_LOGICQ : CC_OP_LOGICL;
                break;
            }
        }
    }
    if (flags) {
        tcg_out_st(s, TCG_TYPE_I64, cc_src, TCG_AREG0,
                   offsetof(CPUX86State, cc_src));
        tcg_out_st(s, TCG_TYPE_I64, cc_dst, TCG_AREG0,
                   offsetof(CPUX86State, cc_dst));
        tcg_out_sti(s, TCG_TYPE_I32, cc, TCG_AREG0,
                    offsetof(CPUX86State, cc_op));
    }
    tcg_out_movi(s, TCG_TYPE_I64, TCG_REG_RAX, tb->pc);
    tcg_out_st(s, TCG_TYPE_I64, TCG_REG_RAX, TCG_AREG0,
               offsetof(CPUX86State, eip));
    tcg_out_label(s, normal, s->code_ptr);
}

/* A register plus its own signed low k bits has the same upper bits.
 * For the unsigned low part r, r + sign_extend(r) is 2r or 2r - 2^k,
 * always in [0, 2^k). A byte or word ADD can therefore run alongside
 * the MOVSX. Require a straight body with no use of the ADD flags. */
static unsigned loop_signed_adds(const X86ScalarLoop *loop, unsigned *narrow)
{
    unsigned dwords = 0, qwords = 0, clear = 0;
    bool wide = false;

    if (!loop->limit || loop->bias || loop->before || loop->access ||
        loop->joins || loop->select || loop->flag_sources || loop->count_cl ||
        loop->memory || loop->table_ops || loop->vectors || loop->flagless) {
        return 0;
    }
    for (unsigned i = 0; i < loop->body; ++i) {
        const X86ScalarInsn *mov = &loop->ops[i];
        const X86ScalarInsn *add = mov + 1;

        wide |= mov->wide || mov->op == SC_MOVSXD;
        if ((mov->op != SC_MOVSX8 && mov->op != SC_MOVSX16) ||
            i + 1 == loop->body || add->op != SC_ADD || add->immediate ||
            add->wide != mov->wide || mov->dst == mov->src ||
            add->dst != mov->src || add->src != mov->dst) {
            continue;
        }
        if (mov->wide) {
            qwords |= 1u << i;
        } else {
            dwords |= 1u << i;
            clear |= 1u << add->dst;
        }
    }
    /* A dword ADD also clears the high half. Do so on load only when
     * no body instruction can read or replace it with nonzero bits.
     * The register-only loop executes a full body before any spill. */
    if (wide) {
        return qwords;
    }
    *narrow = clear;
    return dwords;
}

static void tcg_out_signed_add(TCGContext *s, const X86ScalarInsn *mov,
                               const TCGReg *regs)
{
    const X86ScalarInsn *next = mov + 2;
    TCGReg dst = regs[mov->src];
    int opc = mov->op == SC_MOVSX8 ? OPC_ARITH_EbGb | P_REXB_R | P_REXB_RM
                                    : OPC_ARITH_EvGv | P_DATA16;

    /* Keep the extended value unless the next instruction overwrites
     * it from another register. The latch cannot be an extension. */
    if ((next->op != SC_MOVZX8 && next->op != SC_MOVZX16 &&
         next->op != SC_MOVSX8 && next->op != SC_MOVSX16) ||
        next->dst != mov->dst || next->src == mov->dst) {
        tcg_out_loop_op(s, mov, regs, regs[mov->dst], false, TCG_REG_RAX,
                        -1, 0, 0);
    }
    tcg_out_modrm(s, opc, dst, dst);
}

/* Reverse a condition on a register comparison by flipping these
 * bits. A and BE can use CF alone. G and LE no longer need ZF and
 * E and NE are symmetric. Other readers keep the original order. */
static int loop_condition_flip(unsigned condition)
{
    switch (condition | 1) {
    case X86_CONDITION_A:
        return X86_CONDITION_A ^ X86_CONDITION_B;
    case X86_CONDITION_G:
        return X86_CONDITION_G ^ X86_CONDITION_L;
    case X86_CONDITION_NE:
        return 0;
    default:
        return -1;
    }
}

static void loop_reverse_compares(X86ScalarLoop *loop)
{
    unsigned sources = loop->flag_sources;

    if (!loop->limit || loop->before || loop->bias || loop->memory ||
        loop->select || loop->joins || loop->flagless || loop->table_ops) {
        return;
    }
    while (sources) {
        unsigned i = ctz32(sources);
        X86ScalarInsn *cmp = &loop->ops[i];
        bool benefit = false;
        unsigned j, end;
        uint8_t tmp;

        sources &= sources - 1;
        if (cmp->op != SC_CMP || cmp->immediate) {
            continue;
        }
        /* The planner records every source used by CMOV and SETcc.
         * The latch writes fresh flags. Check every reader in between
         * before changing either the comparison or its conditions. */
        end = sources ? ctz32(sources) : loop->body;
        for (j = i + 1; j < end; ++j) {
            const X86ScalarInsn *op = &loop->ops[j];
            if (op->op == SC_ADC || op->op == SC_SBB) {
                break;
            }
            if (op->op == SC_CMOV || op->op == SC_SETCC) {
                int mask = loop_condition_flip(op->condition);
                if (mask < 0) {
                    break;
                }
                benefit |= (op->condition | 1) == X86_CONDITION_A;
            }
        }
        if (j != end || !benefit) {
            continue;
        }
        tmp = cmp->src;
        cmp->src = cmp->dst;
        cmp->dst = tmp;
        for (j = i + 1; j < end; ++j) {
            X86ScalarInsn *op = &loop->ops[j];
            if (op->op == SC_CMOV || op->op == SC_SETCC) {
                op->condition ^= loop_condition_flip(op->condition);
            }
        }
    }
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
    X86CodePart part = {tb->pc, tb->icount, tb->size};
    X86ScalarLoop loop;
    unsigned assigned = 0, nvec = 0;

    /* At most one host operation per body instruction, two register transfers
     * per guest register, plus the guards, flag save and back edge. */
    QEMU_BUILD_BUG_ON(X86_LOOP_MAX_INSNS > 32);
    QEMU_BUILD_BUG_ON(X86_LOOP_MAX_INSNS * 16 + ARRAY_SIZE(available) * 16 +
                      LOOP_XMM_COUNT * 20 + 352 > TCG_HIGHWATER);
    if ((tb->x86_register_jump || tb->x86_dispatch_reg) &&
        tcg_out_register_link(s, tb)) {
        return;
    }
    if (s->x86_first_size) {
        part.insns = s->x86_first_insns;
        part.size = s->x86_first_size;
    }
    if (!x86_plan_loop(s->uc->cpu, tb, &part, &loop)) {
        return;
    }
    if (loop.run.steps && !loop.limit) {
        tcg_out_countdown_run(s, tb, &loop);
        return;
    }
    if (loop.count_cl) {
        /* A count in CL has to be in the host's CL: the guest's RCX takes
         * the first available register, which is RCX. */
        tcg_debug_assert(available[0] == TCG_REG_RCX &&
                         (loop.used & (1u << R_ECX)));
        regs[R_ECX] = available[assigned++];
    }
    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if ((loop.used & (1u << r)) && !(loop.count_cl && r == R_ECX)) {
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
    s->x86_loop_bytes = part.size;
    tb->x86_loop_size = MAX(loop.extent, tb->size);
    tb->x86_loop_before = loop.before;
    tb->x86_loop_icount = counted ? loop.icount : 0;
    const X86ScalarInsn *latch = &loop.ops[loop.body];
    TCGReg count = regs[latch->dst];
    TCGType width = latch->wide ? TCG_TYPE_I64 : TCG_TYPE_I32;
    int w = latch->wide ? P_REXW : 0;
    TCGLabel *normal = gen_new_label(s);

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
    if (loop.run.steps) {
        tcg_debug_assert(loop.limit && !loop.bias && !counted);
        tcg_out_countup_run(s, tb, &loop.run, trips, normal);
        tcg_out_ld(s, width, count, TCG_AREG0,
                   offsetof(CPUX86State, regs[latch->dst]));
        tcg_out_loop_finish(s, tb, &loop, regs, count, normal);
        return;
    }

    const int record = (int)offsetof(X86CPU, loops[x86_loop_record(tb)]) -
                       (int)offsetof(X86CPU, env);
    if (loop.access & X86_LOOP_INDEXED) {
        const int waits = record + (int)offsetof(X86LoopRecord, waits);
        TCGLabel *enter = gen_new_label(s);

        X86_CPU(s->uc->cpu)->loops[x86_loop_record(tb)] = (X86LoopRecord){0};
        tcg_out_modrm_offset(s, OPC_ARITH_EvIb, ARITH_CMP, TCG_AREG0, waits);
        tcg_out8(s, 0);
        tcg_out_jxx(s, JCC_JE, enter, 1);
        tcg_out_modrm_offset(s, OPC_ARITH_EvIb, ARITH_SUB, TCG_AREG0, waits);
        tcg_out8(s, 1);
        tcg_out_jxx(s, JCC_JMP, normal, 0);
        tcg_out_label(s, enter, s->code_ptr);
    }
    /* A memory guard uses both the address argument and the pointer
     * result. Exchange the trip count through per-CPU scratch instead. */
    const int trip_offset = (int)offsetof(X86CPU, loop_trips) -
                            (int)offsetof(X86CPU, env);
    if (counted || (loop.access & X86_LOOP_INDEXED)) {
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
    TCGLabel *body = gen_new_label(s);
    TCGLabel *spill = gen_new_label(s);
    unsigned narrow = 0, signed_adds = 0;

    if (!counted && !s->uc->active_hook_entries) {
        signed_adds = loop_signed_adds(&loop, &narrow);
        if (loop.flag_sources) {
            loop_reverse_compares(&loop);
        }
    }

    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if (loop.used & (1u << r)) {
            TCGType type = (narrow & (1u << r)) ? TCG_TYPE_I32 : TCG_TYPE_I64;
            tcg_out_ld(s, type, regs[r], TCG_AREG0,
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
        tcg_out_loop_bias(s, mem, addr_w, record);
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
                             record + offsetof(X86LoopRecord, limit));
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
        if (signed_adds & (1u << i)) {
            tcg_out_signed_add(s, &loop.ops[i], regs);
            ++i;
            continue;
        }
        if (have_bmi2 && loop.count_cl &&
            tcg_out_loop_shift(s, &loop, regs, &i)) {
            continue;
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
        } else if (loop.ops[i].op == SC_TEST &&
                   (loop.flag_sources & (1u << i))) {
            tcg_out_loop_test(s, &loop.ops[i], regs);
        } else if (loop.ops[i].op == SC_ALU_IMM8 ||
                   loop.ops[i].op == SC_ONE_MEM8) {
            /* A constant is where the others have a register. */
            tcg_out_loop_op(s, &loop.ops[i], regs, TCG_REG_RAX,
                            !recover && loop.carry == (int)i, TCG_REG_RAX,
                            index, scale, mem ? mem->value : 0);
        } else if (loop.carry_kept & (1u << i)) {
            /* The saved carry goes in as CF, a count of zero leaves it
             * there, and whatever CF is then is saved again. */
            tcg_out_modrm(s, OPC_GRP8_EvIb, EXT8_BT, TCG_REG_EDX);
            tcg_out8(s, 0);
            tcg_out_loop_op(s, &loop.ops[i], regs, regs[loop.ops[i].dst],
                            false, TCG_REG_RAX, index, scale, 0);
            tcg_out_modrm(s, OPC_SETCC | JCC_JB, 0, TCG_REG_EDX);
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
    if (index >= 0) {
        tcg_out_st(s, TCG_TYPE_I64, TCG_REG_RSI, TCG_AREG0,
                   record + offsetof(X86LoopRecord, checked));
    }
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
    tcg_out_loop_finish(s, tb, &loop, regs, count, normal);
}
