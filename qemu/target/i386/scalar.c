/* SPDX-License-Identifier: LGPL-2.1-or-later
 * First-pass execution of unobserved scalar x86 instructions.
 * Copyright (c) 2026 NeverD contributors
 */
#include "qemu/osdep.h"
#include "cpu.h"
#include "exec/exec-all.h"
#include "exec/helper-proto.h"
#include "exec/cpu_ldst.h"
#include "qemu/atomic.h"
#include "scalar.h"
#include "uc_priv.h"

/* Group 1 extensions and the corresponding primary opcodes. Carry-consuming
 * instructions, prefixes other than one REX, and all other forms use TCG. */
static const X86ScalarOp group1[] = {
    SC_ADD, SC_OR, SC_INVALID, SC_INVALID, SC_AND, SC_SUB, SC_XOR, SC_CMP,
};

int x86_decode_scalar(const uint8_t *code, unsigned available, bool code64,
                      X86ScalarInsn *insn)
{
    unsigned n = 0, rex = 0, bytes = 0;
    unsigned op, modrm, ext, rm, reg;

    if (!available) {
        return -1;
    }
    op = code[n++];
    if (code64 && (op & 0xf0) == 0x40) {
        rex = op;
        if (n == available) {
            return -1;
        }
        op = code[n++];
    }
    *insn = (X86ScalarInsn){ .wide = (rex & 8) != 0 };
    if ((op & 0xf8) == 0xb8) {
        insn->op = SC_MOV;
        insn->dst = (op & 7) | ((rex & 1) << 3);
        bytes = insn->wide ? 8 : 4;
    } else if (!code64 && (op & 0xf0) == 0x40) {
        insn->op = op & 8 ? SC_DEC : SC_INC;
        insn->dst = op & 7;
    } else if (op == 0xeb || op == 0xe9 || op == 0x74 || op == 0x75) {
        insn->op = op == 0x74 ? SC_JZ : op == 0x75 ? SC_JNZ : SC_JMP;
        bytes = op == 0xe9 ? 4 : 1;
    } else if ((op < 0x40 && (op & 7) == 5) || op == 0xa9) {
        insn->op = op == 0xa9 ? SC_TEST : group1[op >> 3];
        insn->dst = R_EAX;
        bytes = 4;
    } else {
        /* Only request a ModR/M byte for an admitted opcode. */
        if (!((op & 0xc5) == 1 || op == 0x81 || op == 0x83 ||
              op == 0x85 || op == 0x89 || op == 0x8b || op == 0xc1 ||
              op == 0xc7 || op == 0xd1 || op == 0xff)) {
            return 0;
        }
        if (n == available) {
            return -1;
        }
        modrm = code[n++];
        ext = (modrm >> 3) & 7;
        rm = (modrm & 7) | ((rex & 1) << 3);
        reg = ext | ((rex & 4) << 1);
        insn->dst = rm;
        insn->src = reg;
        if (modrm < 0xc0) {
            /* A plain base plus an optional displacement. SIB and
             * absolute or PC-relative addresses remain with TCG. */
            if ((op != 0x89 && op != 0x8b) || (modrm & 7) == 4 ||
                (modrm & 0xc7) == 5) {
                return 0;
            }
            insn->op = op == 0x89 ? SC_STORE : SC_LOAD;
            insn->dst = reg;
            insn->src = rm;
            bytes = modrm >= 0x80 ? 4 : modrm >= 0x40 ? 1 : 0;
        } else if (op == 0x81 || op == 0x83) {
            insn->op = group1[ext];
            bytes = op == 0x83 ? 1 : 4;
        } else if (op == 0xc7 && !ext) {
            insn->op = SC_MOV;
            bytes = 4;
        } else if (op == 0xff && ext <= 1) {
            insn->op = ext ? SC_DEC : SC_INC;
        } else if ((op == 0xc1 || op == 0xd1) && ext <= 1) {
            insn->op = ext ? SC_ROR : SC_ROL;
            insn->value = 1;
            bytes = op == 0xc1;
        } else if (op == 0x85) {
            insn->op = SC_TEST;
        } else if ((op & 0xc5) == 1 || op == 0x89 || op == 0x8b) {
            insn->op = op >= 0x80 ? SC_MOV : group1[op >> 3];
            if (op & 2) {
                insn->dst = reg;
                insn->src = rm;
            }
        }
    }
    if (insn->op == SC_INVALID) {
        return 0;
    }
    if (bytes) {
        if (n + bytes > available) {
            return -1;
        }
        insn->immediate = true;
        if (bytes == 1) {
            insn->value = (int8_t)code[n];
        } else if (bytes == 4) {
            insn->value = (int32_t)ldl_le_p(code + n);
        } else {
            insn->value = ldq_le_p(code + n);
        }
    }
    return n + bytes;
}

/* The regular TLB is the sole authority for access permissions and slow
 * paths. Never bypass a write trap, observer, device or split access. */
static bool scalar_memory(CPUX86State *env, const X86ScalarInsn *insn,
                          bool code64)
{
    target_ulong addr = env->regs[insn->src] + insn->value;
    unsigned width = insn->wide ? 8 : 4;
    bool load = insn->op == SC_LOAD;
    void *p;

    if (!code64) {
        addr = (uint32_t)addr;
    }
    if ((addr & ~TARGET_PAGE_MASK) > TARGET_PAGE_SIZE - width) {
        return false;
    }
    p = tlb_vaddr_to_host(env, addr, load ? MMU_DATA_LOAD : MMU_DATA_STORE,
                          cpu_mmu_index(env, false));
    if (!p) {
        return false;
    }
    if (load) {
        env->regs[insn->dst] = insn->wide ? ldq_le_p(p) : ldl_le_p(p);
    } else if (insn->wide) {
        stq_le_p(p, env->regs[insn->dst]);
    } else {
        stl_le_p(p, env->regs[insn->dst]);
    }
    return true;
}

/* Keep the same lazy flag representation as the translator. In particular
 * INC and DEC retain carry, and ROL/ROR replace only overflow and carry. */
static bool scalar_execute(CPUX86State *env, const X86ScalarInsn *insn,
                           bool code64, target_ulong *next)
{
    target_ulong mask = insn->wide ? UINT64_MAX : UINT32_MAX;
    target_ulong a = env->regs[insn->dst] & mask;
    target_ulong b = insn->immediate ? insn->value : env->regs[insn->src];
    target_ulong result;
    CCOp op;

    switch (insn->op) {
    case SC_LOAD:
    case SC_STORE:
        return scalar_memory(env, insn, code64);
    case SC_MOV:
        env->regs[insn->dst] = b & mask;
        return true;
    case SC_JZ:
    case SC_JNZ:
        if (!!(cpu_cc_compute_all(env, env->cc_op) & CC_Z) !=
            (insn->op == SC_JZ)) {
            return true;
        }
        /* fall through */
    case SC_JMP:
        *next += insn->value;
        return code64 || *next <= UINT32_MAX;
    case SC_ADD:
        result = a + b;
        env->cc_src = b;
        op = insn->wide ? CC_OP_ADDQ : CC_OP_ADDL;
        break;
    case SC_CMP:
    case SC_SUB:
        result = a - b;
        env->cc_src = b;
        op = insn->wide ? CC_OP_SUBQ : CC_OP_SUBL;
        break;
    case SC_OR:
    case SC_AND:
    case SC_TEST:
    case SC_XOR:
        result = insn->op == SC_OR ? a | b :
                 insn->op == SC_XOR ? a ^ b : a & b;
        op = insn->wide ? CC_OP_LOGICQ : CC_OP_LOGICL;
        break;
    case SC_INC:
    case SC_DEC:
        env->cc_src = helper_cc_compute_c(env->cc_dst, env->cc_src,
                                          env->cc_src2, env->cc_op);
        if (insn->op == SC_INC) {
            result = a + 1;
            op = insn->wide ? CC_OP_INCQ : CC_OP_INCL;
        } else {
            result = a - 1;
            op = insn->wide ? CC_OP_DECQ : CC_OP_DECL;
        }
        break;
    case SC_ROL:
    case SC_ROR: {
        unsigned bits = insn->wide ? 64 : 32;
        unsigned shift = insn->value & (bits - 1);
        bool right = insn->op == SC_ROR;
        if (!shift) {
            env->regs[insn->dst] = a;
            return true;
        }
        if (right) {
            shift = bits - shift;
        }
        result = ((a << shift) | (a >> (bits - shift))) & mask;
        env->cc_src = cpu_cc_compute_all(env, env->cc_op);
        env->cc_dst = right ? result >> (bits - 1) : result & 1;
        env->cc_src2 = ((result >> (bits - 1 - right)) & 1) ^ env->cc_dst;
        env->cc_op = CC_OP_ADCOX;
        env->regs[insn->dst] = result;
        return true;
    }
    default:
        return false;
    }
    env->cc_op = op;
    env->cc_dst = result & mask;
    if (insn->op != SC_CMP && insn->op != SC_TEST) {
        env->regs[insn->dst] = env->cc_dst;
    }
    return true;
}

static bool scalar_mode(CPUState *cpu, CPUX86State *env, bool code64)
{
    return (env->hflags & HF_CS32_MASK) &&
           code64 == (cpu->uc->mode == UC_MODE_64) &&
           !(env->hflags & (HF_INHIBIT_IRQ_MASK | HF_GUEST_MASK |
                            HF_MPX_EN_MASK | HF_MPX_IU_MASK | HF_SMM_MASK)) &&
           !(env->hflags2 & HF2_NPT_MASK) &&
           !(env->eflags & (TF_MASK | RF_MASK | VM_MASK | AC_MASK)) &&
           !(env->cr[0] & CR0_PG_MASK) && !env->segs[R_CS].base &&
           !env->segs[R_DS].base && !env->segs[R_SS].base &&
           !cpu->singlestep_enabled && QTAILQ_EMPTY(&cpu->breakpoints) &&
           QTAILQ_EMPTY(&cpu->watchpoints) &&
           cpu->cc->tlb_fill == cpu->cc->tlb_fill_cpu;
}

/* Read a second page only when the first page ends mid-instruction.
 * Failed probes and unrecognized encodings fall back at the original PC. */
static int scalar_cross_page(CPUX86State *env, target_ulong pc,
                             const uint8_t *code, unsigned available,
                             bool code64, X86ScalarInsn *insn)
{
    uint8_t bytes[TARGET_MAX_INSN_SIZE];
    const uint8_t *rest;

    if (available >= sizeof(bytes) || pc + available < pc ||
        (!code64 && pc + available > UINT32_MAX)) {
        return 0;
    }
    rest = tlb_vaddr_to_host(env, pc + available, MMU_INST_FETCH,
                             cpu_mmu_index(env, true));
    if (!rest) {
        return 0;
    }
    memcpy(bytes, code, available);
    memcpy(bytes + available, rest, sizeof(bytes) - available);
    return x86_decode_scalar(bytes, sizeof(bytes), code64, insn);
}

bool x86_run_scalar(CPUState *cpu)
{
    CPUX86State *env = cpu->env_ptr;
    uc_engine *uc = cpu->uc;
    bool code64 = (env->hflags & HF_CS64_MASK) != 0;
    target_ulong pc = env->eip, page = -1;
    const uint8_t *base = NULL;
    size_t left = uc->emu_count;
    target_ulong until = uc->exits[0];

    if (!scalar_mode(cpu, env, code64)) {
        return false;
    }
    while (pc != until && !atomic_read(&cpu->exit_request)) {
        X86ScalarInsn insn;
        unsigned offset = pc & ~TARGET_PAGE_MASK;
        unsigned available = TARGET_PAGE_SIZE - offset;
        target_ulong next;
        int size;

        if (unlikely((pc & TARGET_PAGE_MASK) != page)) {
            page = pc & TARGET_PAGE_MASK;
            base = tlb_vaddr_to_host(env, page, MMU_INST_FETCH,
                                     cpu_mmu_index(env, true));
            if (!base) {
                break;
            }
        }
        size = x86_decode_scalar(base + offset, available, code64, &insn);
        if (unlikely(size < 0)) {
            size = scalar_cross_page(env, pc, base + offset, available,
                                     code64, &insn);
        }
        if (size <= 0) {
            break;
        }
        next = pc + size;
        if (next < pc || (!code64 && next > UINT32_MAX) ||
            !scalar_execute(env, &insn, code64, &next)) {
            break;
        }
        /* Give back edges to the normal JIT. Commit an exact budget before
         * attempting to resolve the next fetch. */
        bool backedge = next <= pc;
        pc = next;
        if ((left && !--left) || backedge) {
            break;
        }
    }
    env->eip = pc;
    uc->emu_counter = uc->emu_count - left;
    return pc == until || (uc->emu_count && !left);
}
