/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Lower hot, validated straight-line prefixes using the x86-64 backend.
 * Copyright (c) 2026 NeverD contributors
 */
#define X86_SHORT_SLOT_BYTES 384

/* Use the same typed instructions as the loop emitter. The two arguments
 * supply the live CPU and the one checked RAM operand. No guest address or
 * RAM pointer is embedded in a slot. R8..R11 are volatile in both ABIs. */
X86ShortEntry x86_compile_short(CPUState *cpu, const X86ShortBlock *block,
                                const X86ShortPlan *plan)
{
    static const TCGReg available[] = {
        TCG_REG_R8, TCG_REG_R9, TCG_REG_R10, TCG_REG_R11,
    };
    TCGContext *s = cpu->uc->tcg_ctx;
    TCGReg env = tcg_target_call_iarg_regs[0];
    TCGReg regs[CPU_NB_REGS];
    unsigned assigned = 0;
    unsigned slot = block - X86_CPU(cpu)->short_blocks;
    uint8_t *begin;
    tcg_insn_unit *saved;

    /* One instruction per operation, two transfers per register,
     * three lazy flag stores, argument setup and return. No labels,
     * pools or calls are emitted. */
    QEMU_BUILD_BUG_ON(X86_SHORT_MAX_INSNS * 16 + ARRAY_SIZE(available) * 16 +
                      3 * 16 + 16 > X86_SHORT_SLOT_BYTES);
    if (ctpop32(plan->used) > ARRAY_SIZE(available)) {
        return NULL;
    }
    if (!s->code_gen_prologue && !x86_init_codegen(s)) {
        return NULL;
    }
    begin = (uint8_t *)s->code_gen_prologue -
            (X86_SHORT_CACHE_SIZE - slot) * X86_SHORT_SLOT_BYTES;
    saved = s->code_ptr;
    s->code_ptr = begin;
    tcg_out32(s, 0xfa1e0ff3); /* ENDBR64 */
    if (block->access) {
        tcg_out_mov(s, TCG_TYPE_PTR, TCG_REG_RAX, tcg_target_call_iarg_regs[1]);
    }
    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if (plan->used & (1u << r)) {
            regs[r] = available[assigned++];
            tcg_out_ld(s, TCG_TYPE_I64, regs[r], env,
                       offsetof(CPUX86State, regs[r]));
        }
    }
    for (unsigned i = 0; i < plan->count; ++i) {
        const X86ScalarInsn *op = &block->ops[i];
        bool live = i == block->first_live_flags && plan->cc != CC_OP_DYNAMIC;
        if (live && (op->op == SC_ADD || op->op == SC_SUB)) {
            /* Preserve the original RHS even for ADD reg,reg. All decoded
             * binary immediates are sign-extended from at most 32 bits. */
            if (op->immediate) {
                if (!tcg_out_sti(s, TCG_TYPE_I64, op->value, env,
                                 offsetof(CPUX86State, cc_src))) {
                    s->code_ptr = saved;
                    return NULL;
                }
            } else {
                tcg_out_st(s, TCG_TYPE_I64, regs[op->src], env,
                           offsetof(CPUX86State, cc_src));
            }
        }
        tcg_out_loop_op(s, op, regs, regs[op->dst], false, TCG_REG_RAX,
                        -1, 0, op->value);
        if (live) {
            tcg_out_st(s, TCG_TYPE_I64, regs[op->dst], env,
                       offsetof(CPUX86State, cc_dst));
            tcg_out_sti(s, TCG_TYPE_I32, plan->cc, env,
                        offsetof(CPUX86State, cc_op));
        }
    }
    for (unsigned r = 0; r < CPU_NB_REGS; ++r) {
        if (plan->written & (1u << r)) {
            tcg_out_st(s, TCG_TYPE_I64, regs[r], env,
                       offsetof(CPUX86State, regs[r]));
        }
    }
    tcg_out_opc(s, OPC_RET, 0, 0, 0);
    g_assert(s->code_ptr - begin <= X86_SHORT_SLOT_BYTES);
    flush_icache_range((uintptr_t)begin, (uintptr_t)s->code_ptr);
    s->code_ptr = saved;
    return (X86ShortEntry)begin;
}
