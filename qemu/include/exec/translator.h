/*
 * Generic intermediate code generation.
 * Modified by NeverD contributors, 2026-12-27: how far the code is read;
 * instructions that a block leaves to the next one.
 * Modified by NeverD contributors, 2026-12-29: code is read from the host's
 * memory.
 *
 * Copyright (C) 2016-2017 Lluís Vilanova <vilanova@ac.upc.edu>
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef EXEC__TRANSLATOR_H
#define EXEC__TRANSLATOR_H

/*
 * Include this header from a target-specific file, and add a
 *
 *     DisasContextBase base;
 *
 * member in your target-specific DisasContext.
 */


#include "qemu/bswap.h"
#include "exec/exec-all.h"
#include "exec/cpu_ldst.h"
#include "tcg/tcg.h"


/**
 * DisasJumpType:
 * @DISAS_NEXT: Next instruction in program order.
 * @DISAS_TOO_MANY: Too many instructions translated.
 * @DISAS_NORETURN: Following code is dead.
 * @DISAS_TARGET_*: Start of target-specific conditions.
 *
 * What instruction to disassemble next.
 */
typedef enum DisasJumpType {
    DISAS_NEXT,
    DISAS_TOO_MANY,
    DISAS_NORETURN,
    DISAS_TARGET_0,
    DISAS_TARGET_1,
    DISAS_TARGET_2,
    DISAS_TARGET_3,
    DISAS_TARGET_4,
    DISAS_TARGET_5,
    DISAS_TARGET_6,
    DISAS_TARGET_7,
    DISAS_TARGET_8,
    DISAS_TARGET_9,
    DISAS_TARGET_10,
    DISAS_TARGET_11,
} DisasJumpType;

/**
 * DisasContextBase:
 * @tb: Translation block for this disassembly.
 * @pc_first: Address of first guest instruction in this TB.
 * @pc_next: Address of next guest instruction in this TB (current during
 *           disassembly).
 * @is_jmp: What instruction to disassemble next.
 * @num_insns: Number of translated instructions (including current).
 * @max_insns: Maximum number of instructions to be translated in this TB.
 * @singlestep_enabled: "Hardware" single stepping enabled.
 * @code_end: End of the code that the last instruction depends on, if that
 *            is behind @pc_next.
 * @insn_ops: The last operation in front of the current instruction.
 *
 * Architecture-agnostic disassembly context.
 */
typedef struct DisasContextBase {
    TranslationBlock *tb;
    target_ulong pc_first;
    target_ulong pc_next;
    DisasJumpType is_jmp;
    int num_insns;
    int max_insns;
    bool singlestep_enabled;
    target_ulong code_end;
    TCGOp *insn_ops;
} DisasContextBase;

/**
 * TranslatorOps:
 * @init_disas_context:
 *      Initialize the target-specific portions of DisasContext struct.
 *      The generic DisasContextBase has already been initialized.
 *
 * @tb_start:
 *      Emit any code required before the start of the main loop,
 *      after the generic gen_tb_start().
 *
 * @insn_start:
 *      Emit the tcg_gen_insn_start opcode.
 *
 * @breakpoint_check:
 *      When called, the breakpoint has already been checked to match the PC,
 *      but the target may decide the breakpoint missed the address
 *      (e.g., due to conditions encoded in their flags).  Return true to
 *      indicate that the breakpoint did hit, in which case no more breakpoints
 *      are checked.  If the breakpoint did hit, emit any code required to
 *      signal the exception, and set db->is_jmp as necessary to terminate
 *      the main loop.
 *
 * @translate_insn:
 *      Disassemble one instruction and set db->pc_next for the start
 *      of the following instruction.  Set db->is_jmp as necessary to
 *      terminate the main loop.
 *
 * @tb_stop:
 *      Emit any opcodes required to exit the TB, based on db->is_jmp.
 * @pc_sync:
 *      Sync pc at this point
 */
typedef struct TranslatorOps {
    void (*init_disas_context)(DisasContextBase *db, CPUState *cpu);
    void (*tb_start)(DisasContextBase *db, CPUState *cpu);
    void (*insn_start)(DisasContextBase *db, CPUState *cpu);
    bool (*breakpoint_check)(DisasContextBase *db, CPUState *cpu,
                             const CPUBreakpoint *bp);
    void (*translate_insn)(DisasContextBase *db, CPUState *cpu);
    void (*tb_stop)(DisasContextBase *db, CPUState *cpu);
    void (*pc_sync)(DisasContextBase *db, CPUState *cpu);
} TranslatorOps;

/**
 * translator_loop:
 * @ops: Target-specific operations.
 * @db: Disassembly context.
 * @cpu: Target vCPU.
 * @tb: Translation block.
 * @max_insns: Maximum number of insns to translate.
 *
 * Generic translator loop.
 *
 * Translation will stop in the following cases (in order):
 * - When is_jmp set by #TranslatorOps::breakpoint_check.
 *   - set to DISAS_TOO_MANY exits after translating one more insn
 *   - set to any other value than DISAS_NEXT exits immediately.
 * - When is_jmp set by #TranslatorOps::translate_insn.
 *   - set to any value other than DISAS_NEXT exits immediately.
 * - When the TCG operation buffer is full.
 * - When single-stepping is enabled (system-wide or on the current vCPU).
 * - When too many instructions have been translated.
 */
void translator_loop(const TranslatorOps *ops, DisasContextBase *db,
                     CPUState *cpu, TranslationBlock *tb, int max_insns);

void translator_loop_temp_check(DisasContextBase *db);

/* Takes back all operations of the current instruction. The block ends in
 * front of it. A target calls this for an instruction, not the first one, that
 * turns out to go on in another page: to fetch the rest can fault, which is a
 * fault of this instruction once those in front of it have run. */
static inline void translator_leave_insn(TCGContext *tcg_ctx,
                                         DisasContextBase *db)
{
    TCGOp *op;

    tcg_debug_assert(db->num_insns > 1);
    while ((op = tcg_last_op(tcg_ctx)) != db->insn_ops) {
        tcg_op_remove(tcg_ctx, op);
    }
    db->num_insns--;
    db->is_jmp = DISAS_TOO_MANY;
}

/*
 * Translator Load Functions
 *
 * These are intended to replace the direct usage of the cpu_ld*_code
 * functions and are mandatory for front-ends that have been migrated
 * to the common translator_loop. These functions are only intended
 * to be called from the translation stage and should not be called
 * from helper functions. Those functions should be converted to encode
 * the relevant information at translation time.
 */

/**
 * translator_open_page
 * @env: CPU state
 * @pc: Address that code has just been loaded from
 *
 * Further loads of the block from this page take the bytes as they are in
 * host memory, if a load would do no more than that: the TLB has the page
 * without a mark, as devices and memory that must not be executed have one. A
 * load from another page can call back, and a callback can change all that, so
 * the page is closed in front of it.
 */
void translator_open_page(CPUArchState *env, target_ulong pc);

#define GEN_TRANSLATOR_LD(fullname, type, load_fn, swap_fn, host_fn)    \
    static inline type                                                  \
    fullname ## _swap(TCGContext *tcg_ctx, CPUArchState *env, abi_ptr pc, bool do_swap)      \
    {                                                                   \
        const uint64_t at = (uint64_t)pc - tcg_ctx->code_page.addr;     \
        type ret;                                                       \
                                                                        \
        if (likely(at < tcg_ctx->code_page.size &&                      \
                   at + sizeof(type) <= tcg_ctx->code_page.size)) {     \
            ret = host_fn(tcg_ctx->code_page.host + at);                \
        } else {                                                        \
            tcg_ctx->code_page.size = 0;                                \
            ret = load_fn(env, pc);                                     \
            translator_open_page(env, pc);                              \
        }                                                               \
        tcg_ctx->code_read = MAX(tcg_ctx->code_read,                    \
                                 (uint64_t)pc + sizeof(type));          \
        if (do_swap) {                                                  \
            ret = swap_fn(ret);                                         \
        }                                                               \
        return ret;                                                     \
    }                                                                   \
                                                                        \
    static inline type fullname(TCGContext *tcg_ctx, CPUArchState *env, abi_ptr pc)          \
    {                                                                   \
        return fullname ## _swap(tcg_ctx, env, pc, false);                       \
    }

GEN_TRANSLATOR_LD(translator_ldub, uint8_t, cpu_ldub_code, /* no swap */,
                  ldub_p)
GEN_TRANSLATOR_LD(translator_ldsw, int16_t, cpu_ldsw_code, bswap16, ldsw_p)
GEN_TRANSLATOR_LD(translator_lduw, uint16_t, cpu_lduw_code, bswap16, lduw_p)
GEN_TRANSLATOR_LD(translator_ldl, uint32_t, cpu_ldl_code, bswap32, ldl_p)
GEN_TRANSLATOR_LD(translator_ldq, uint64_t, cpu_ldq_code, bswap64, ldq_p)
#undef GEN_TRANSLATOR_LD

#endif  /* EXEC__TRANSLATOR_H */
