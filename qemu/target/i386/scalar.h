/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef I386_SCALAR_H
#define I386_SCALAR_H

/* Typed scalar operations shared by first-pass execution and loop planning. */
typedef enum X86ScalarOp {
    SC_INVALID, SC_MOV, SC_LEA, SC_BSWAP,
    /* Memory operations are contiguous. For both binary forms dst
     * names the register operand, including a store's source. */
    SC_LOAD8, SC_LOAD16, SC_LOAD, SC_STORE, SC_ALU_LOAD, SC_ALU_STORE,
    /* Operations from SC_ADD through SC_ROR can update arithmetic flags. */
    SC_ADD, SC_SUB, SC_CMP, SC_TEST, SC_TEST_BYTE, SC_OR, SC_AND, SC_XOR,
    SC_IMUL, SC_INC, SC_DEC, SC_SHL, SC_SHR, SC_SAR, SC_ROL, SC_ROR,
    SC_JMP, SC_JCC, SC_PACKED, SC_CMOV, SC_ADC, SC_SBB,
    SC_PUSH, SC_POP, /* Statically balanced leaf stack slots, loops only. */
    SC_TABLE_IMM, /* Non-locking memory update with dead flags, loops only. */
    /* Register operations of loop bodies only. The loop planner alone
     * decodes them: the first pass and the short blocks never see one.
     * Kept behind every range the tests above name. */
    SC_SETCC, /* The low byte of dst from a condition, as SC_CMOV has it. */
    SC_MOVZX8, SC_MOVZX16, SC_MOVSX8, SC_MOVSX16, SC_MOVSXD, /* dst from src */
    SC_NOT, SC_NEG,
    /* Shifts and rotates of dst by CL, from SC_SHL_CL on. */
    SC_SHL_CL, SC_SHR_CL, SC_SAR_CL, SC_ROL_CL, SC_ROR_CL,
    /* Byte operations of loop bodies. Those with a memory operand name
     * it as the wider ones do, with dst the byte register; where the other
     * operand is a constant it is in imm8. Arithmetic is in the field of
     * that name, where SC_MOV stands for a plain copy. */
    SC_LOAD8_LOW,  /* MOV r8,[mem]: the low byte of dst alone */
    SC_STORE8,     /* MOV [mem],r8 */
    SC_ALU_LOAD8,  /* op r8,[mem] */
    SC_ALU_STORE8, /* op [mem],r8 */
    SC_ALU_IMM8,   /* op byte [mem],imm8, or MOV byte [mem],imm8 */
    SC_ALU8,       /* op r8,r8 or op r8,imm8, or MOV of either */
    /* One operand: arithmetic is SC_NOT, SC_NEG, SC_INC or SC_DEC, or a
     * shift or rotate from SC_SHL to SC_ROR by a constant from 1 to 7,
     * which the memory form has in imm8 and the register form in value. */
    SC_ONE_MEM8, /* of byte [mem] */
    SC_ONE8,     /* of r8 */
} X86ScalarOp;

typedef struct X86ScalarInsn {
    uint8_t op; /* X86ScalarOp, kept compact for the step cache. */
    union {
        uint8_t dst;
        uint8_t imm8; /* SC_TABLE_IMM has no register destination. */
    };
    uint8_t src;
    bool wide;
    bool immediate;
    bool indexed;
    union {
        uint8_t index;
        uint8_t condition; /* Encoded condition for SC_JCC or SC_CMOV. */
    };
    uint8_t scale : 2;
    uint8_t arithmetic : 6; /* X86ScalarOp for a binary memory operation. */
    target_ulong value;
} X86ScalarInsn;

/* A MOVZX memory source is narrower than its register destination. */
static inline unsigned scalar_memory_width(const X86ScalarInsn *op)
{
    return op->op == SC_LOAD8 ? 1 : op->op == SC_LOAD16 ? 2 :
           op->wide ? 8 : 4;
}

/* A hit verifies every byte of the decoded instruction on the current
 * executable page. No pointers into guest mappings are retained. */
#define X86_STEP_CACHE_SIZE 32
typedef struct X86StepEntry {
    uint64_t bytes;
    X86ScalarInsn insn;
    uint8_t length;
    bool code64;
} X86StepEntry;

/* Direct-mapped per-CPU cache outside the architectural snapshot.
 * Revalidate the entire code range before any register update. */
#define X86_SHORT_CACHE_BITS 3
#define X86_SHORT_CACHE_SIZE (1u << X86_SHORT_CACHE_BITS)
#define X86_SHORT_MAX_BYTES 64
#define X86_SHORT_MAX_INSNS 12
#if defined(HOST_X86_64) && UINTPTR_MAX == UINT64_MAX && \
    !defined(HAVE_PTHREAD_JIT_PROTECT) && !defined(CONFIG_TCG_INTERPRETER)
#define X86_SHORT_NATIVE
typedef void (*X86ShortEntry)(void *env, void *ram);
#define X86_SHORT_COMPILE_AFTER 8
#endif
typedef struct X86ShortBlock {
    uint8_t bytes[X86_SHORT_MAX_BYTES];
    X86ScalarInsn ops[X86_SHORT_MAX_INSNS];
    uint8_t length;
    uint8_t count;
    uint8_t first_live_flags;
    uint8_t access;
    uint8_t memory_index;
    bool code64;
#ifdef X86_SHORT_NATIVE
    uint8_t warmup;
    uint8_t compiled;
    X86ShortEntry entry;
#endif
} X86ShortBlock;

/* Whether the instruction at PC, which can be fetched there, is one that the
 * interpreter runs and goes on in the next page. */
bool x86_scalar_crosses_page(CPUState *cpu, uint64_t pc);
/* Positive byte length, zero for TCG, negative for an incomplete encoding. */
int x86_decode_scalar(const uint8_t *code, unsigned available, bool code64,
                      X86ScalarInsn *insn);
bool x86_run_scalar(CPUState *cpu);
bool x86_can_link_pages(CPUState *cpu);
unsigned x86_dispatch_hint(CPUState *cpu, target_ulong pc);

/* One observed instruction, decoded and validated before any effect. The
 * operation may point into the step cache or at the decoded copy. */
typedef struct X86ObservedStep {
    const X86ScalarInsn *op;
    X86ScalarInsn decoded;
    target_ulong next;
    int size;
    bool first, code64;
} X86ObservedStep;

static inline bool x86_observed_memory(const X86ObservedStep *step)
{
    return step->op->op >= SC_LOAD8 && step->op->op <= SC_ALU_STORE;
}

bool x86_take_observed_step(struct uc_struct *uc, const X86ObservedStep *step,
                            uint64_t pc, uint64_t until);
/* In cpus.c: the exception target for a memory step, and the ordinary loop
 * after a step that an observer stopped or a fault interrupted. */
bool x86_observed_memory_step(struct uc_struct *uc,
                              const X86ObservedStep *step, uint64_t pc,
                              uint64_t until);
void x86_observed_resume(struct uc_struct *uc);
#endif
