/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef I386_SCALAR_H
#define I386_SCALAR_H

/* Plain scalar instructions admitted for one pass through cold code. */
typedef enum X86ScalarOp {
    SC_INVALID, SC_MOV, SC_LOAD, SC_STORE, SC_ADD, SC_SUB, SC_CMP, SC_TEST,
    SC_OR, SC_AND, SC_XOR, SC_INC, SC_DEC, SC_ROL, SC_ROR, SC_JMP, SC_JZ,
    SC_JNZ
} X86ScalarOp;

typedef struct X86ScalarInsn {
    X86ScalarOp op;
    uint8_t dst;
    uint8_t src;
    bool wide;
    bool immediate;
    target_ulong value;
} X86ScalarInsn;

/* Positive byte length, zero for TCG, negative for an incomplete encoding. */
int x86_decode_scalar(const uint8_t *code, unsigned available, bool code64,
                      X86ScalarInsn *insn);
bool x86_run_scalar(CPUState *cpu);
#endif
