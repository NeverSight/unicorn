/*
 *  M68K helper routines
 *
 *  Copyright (c) 2007 CodeSourcery
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

/* Modified by NeverD contributors, 2026-12-25: CMP2, and the PC after a CHK2
   trap; CAS2 checks its second store before the first. */
/* Modified by NeverD contributors, 2026-12-25: a DIVS that overflows does not
   trap on the host. */
/* Modified by NeverD contributors, 2026-12-26: RTE is a helper that can start
   over, and finds the frame behind a throwaway one on the right stack; the
   traps of divisions and CHK behind the instruction, and their flags; address
   errors of the 68000; the format error of RTE, and the frames of the
   68060. */
/* Modified by NeverD contributors, 2026-12-27: CAS2 with one register for
   both operands; the state frames of FSAVE and FRESTORE. */
#include "qemu/osdep.h"
#include "cpu.h"
#include "exec/helper-proto.h"
#include "exec/exec-all.h"
#include "exec/cpu_ldst.h"

/* RTE or FRESTORE at a frame that the model does not know: it leaves the frame
 * and every register as they are. */
static void QEMU_NORETURN format_error(CPUM68KState *env, uintptr_t ra)
{
    CPUState *cs = env_cpu(env);

    cs->exception_index = EXCP_FORMAT;
    cpu_loop_exit_restore(cs, ra);
}

static void cf_rte(CPUM68KState *env, uintptr_t ra)
{
    const uint32_t sp = env->aregs[7];
    const uint32_t fmt = cpu_ldl_mmuidx_ra(env, sp, MMU_KERNEL_IDX, ra);
    const uint32_t pc = cpu_ldl_mmuidx_ra(env, sp + 4, MMU_KERNEL_IDX, ra);
    const uint32_t format = fmt >> 28;

    if (format < 4 || format > 7) {
        format_error(env, ra);
    }
    /* The format tells how far the stack pointer was from a long word. */
    env->aregs[7] = sp + 4 + format;
    env->pc = pc;
    cpu_m68k_set_sr(env, fmt);
}

/* Of the 68000, whose words are at even addresses, and of CAS on the 68060 */
void m68k_cpu_do_unaligned_access(CPUState *cs, vaddr addr,
                                  MMUAccessType access_type, int mmu_idx,
                                  uintptr_t retaddr)
{
    CPUM68KState *env = cs->env_ptr;

    cs->exception_index = m68k_feature(env, M68K_FEATURE_M68060)
                              ? EXCP_UNIMP_INTEGER
                              : EXCP_ADDRESS;
    cpu_loop_exit_restore(cs, retaddr);
}

/* The length of a stack frame of the 68020 and later models, or 0 for a
 * format that the model does not know */
static uint32_t frame_length(CPUM68KState *env, unsigned format)
{
    const bool m68040 = m68k_feature(env, M68K_FEATURE_M68040);
    const bool m68060 = m68k_feature(env, M68K_FEATURE_M68060);

    switch (format) {
    case 0:
        return 8;
    case 1:
        /* a throwaway frame: the 68060 has one supervisor stack */
        return m68060 ? 0 : 8;
    case 2:
        return 12;
    case 3:
        return m68040 || m68060 ? 12 : 0;
    case 4:
        return m68040 || m68060 ? 16 : 0;
    case 7:
        return m68040 ? 60 : 0;
    case 9:
        return m68040 || m68060 ? 0 : 20;
    case 10:
        return m68040 || m68060 ? 0 : 32;
    case 11:
        return m68040 || m68060 ? 0 : 92;
    default:
        return 0;
    }
}

static void m68k_rte(CPUM68KState *env, uintptr_t ra)
{
    int stack = env->current_sp;
    uint32_t stacks[ARRAY_SIZE(env->sp)];
    uint32_t pc;
    uint16_t sr;
    unsigned format = 0;
    uint32_t length;

    memcpy(stacks, env->sp, sizeof(stacks));
    stacks[stack] = env->aregs[7];
    do {
        uint32_t *sp;

        if (format == 1) {
            /* A throwaway frame: the next one is on the stack that the SR in
             * it selects. */
            stack = m68k_active_stack(env, sr);
        }
        sp = &stacks[stack];
        if ((*sp & 1) && m68k_words_are_aligned(env)) {
            m68k_cpu_do_unaligned_access(env_cpu(env), *sp, MMU_DATA_LOAD,
                                         MMU_KERNEL_IDX, ra);
        }
        sr = cpu_lduw_mmuidx_ra(env, *sp, MMU_KERNEL_IDX, ra);
        pc = cpu_ldl_mmuidx_ra(env, *sp + 2, MMU_KERNEL_IDX, ra);
        if (!m68k_feature(env, M68K_FEATURE_M68010_ISA)) {
            /* the 68000 */
            *sp += 6;
            break;
        }
        format = cpu_lduw_mmuidx_ra(env, *sp + 6, MMU_KERNEL_IDX, ra) >> 12;
        length = frame_length(env, format);
        if (length == 0) {
            format_error(env, ra);
        }
        *sp += length;
    } while (format == 1);

    memcpy(env->sp, stacks, sizeof(stacks));
    env->aregs[7] = stacks[stack];
    env->current_sp = stack;
    env->pc = pc;
    cpu_m68k_set_sr(env, sr);
}

/* It reads all that it needs before it changes anything, and can start over
 * behind an access that has failed, or whose callback has stopped the run. */
void HELPER(rte)(CPUM68KState *env)
{
    if (m68k_feature(env, M68K_FEATURE_M68000)) {
        m68k_rte(env, GETPC());
    } else {
        cf_rte(env, GETPC());
    }
}

static void cf_interrupt_all(CPUM68KState *env, int is_hw)
{
    CPUState *cs = env_cpu(env);
    uint32_t sp;
    uint32_t sr;
    uint32_t fmt;
    uint32_t retaddr;
    uint32_t vector;

    fmt = 0;
    retaddr = env->pc;

    if (!is_hw) {
        switch (cs->exception_index) {
        case EXCP_HALT_INSN:
            cs->halted = 1;
            cs->exception_index = EXCP_HLT;
            cpu_loop_exit(cs);
            return;
        }
        if (cs->exception_index >= EXCP_TRAP0
            && cs->exception_index <= EXCP_TRAP15) {
            /* Move the PC after the trap instruction.  */
            retaddr += 2;
        }
    }

    vector = cs->exception_index << 2;

    sr = env->sr | cpu_m68k_get_ccr(env);

    fmt |= 0x40000000;
    fmt |= vector << 16;
    fmt |= sr;

    env->sr |= SR_S;
    if (is_hw) {
        env->sr = (env->sr & ~SR_I) | (env->pending_level << SR_I_SHIFT);
        env->sr &= ~SR_M;
    }
    cpu_m68k_update_tb_flags(env);
    m68k_switch_sp(env);
    sp = env->aregs[7];
    fmt |= (sp & 3) << 28;

    /* ??? This could cause MMU faults.  */
    sp &= ~3;
    sp -= 4;
    cpu_stl_mmuidx_ra(env, sp, retaddr, MMU_KERNEL_IDX, 0);
    sp -= 4;
    cpu_stl_mmuidx_ra(env, sp, fmt, MMU_KERNEL_IDX, 0);
    env->aregs[7] = sp;
    /* Jump to vector.  */
    env->pc = cpu_ldl_mmuidx_ra(env, env->vbr + vector, MMU_KERNEL_IDX, 0);
}

static inline void do_stack_frame(CPUM68KState *env, uint32_t *sp,
                                  uint16_t format, uint16_t sr,
                                  uint32_t addr, uint32_t retaddr)
{
    if (m68k_feature(env, M68K_FEATURE_M68010_ISA)) {
        /*  all except 68000 */
        CPUState *cs = env_cpu(env);
        switch (format) {
        case 4:
            *sp -= 4;
            cpu_stl_mmuidx_ra(env, *sp, env->pc, MMU_KERNEL_IDX, 0);
            *sp -= 4;
            cpu_stl_mmuidx_ra(env, *sp, addr, MMU_KERNEL_IDX, 0);
            break;
        case 3:
        case 2:
            *sp -= 4;
            cpu_stl_mmuidx_ra(env, *sp, addr, MMU_KERNEL_IDX, 0);
            break;
        }
        *sp -= 2;
        cpu_stw_mmuidx_ra(env, *sp, (format << 12) + (cs->exception_index << 2),
                          MMU_KERNEL_IDX, 0);
    }
    *sp -= 4;
    cpu_stl_mmuidx_ra(env, *sp, retaddr, MMU_KERNEL_IDX, 0);
    *sp -= 2;
    cpu_stw_mmuidx_ra(env, *sp, sr, MMU_KERNEL_IDX, 0);
}

static void m68k_interrupt_all(CPUM68KState *env, int is_hw)
{
    CPUState *cs = env_cpu(env);
    uint32_t sp;
    uint32_t retaddr;
    uint32_t vector;
    uint16_t sr, oldsr;

    retaddr = env->pc;

    if (!is_hw) {
        switch (cs->exception_index) {
        case EXCP_TRAP0:
        case EXCP_TRAP0 + 1:
        case EXCP_TRAP0 + 2:
        case EXCP_TRAP0 + 3:
        case EXCP_TRAP0 + 4:
        case EXCP_TRAP0 + 5:
        case EXCP_TRAP0 + 6:
        case EXCP_TRAP0 + 7:
        case EXCP_TRAP0 + 8:
        case EXCP_TRAP0 + 9:
        case EXCP_TRAP0 + 10:
        case EXCP_TRAP0 + 11:
        case EXCP_TRAP0 + 12:
        case EXCP_TRAP0 + 13:
        case EXCP_TRAP0 + 14:
        case EXCP_TRAP15:
            /* Move the PC after the trap instruction.  */
            retaddr += 2;
            break;
        }
    }

    vector = cs->exception_index << 2;

    sr = env->sr | cpu_m68k_get_ccr(env);

    /*
     * MC68040UM/AD,  chapter 9.3.10
     */

    /* "the processor first make an internal copy" */
    oldsr = sr;
    /* "set the mode to supervisor" */
    sr |= SR_S;
    /* "suppress tracing" */
    sr &= ~SR_T;
    /* "sets the processor interrupt mask" */
    if (is_hw) {
        sr |= (env->sr & ~SR_I) | (env->pending_level << SR_I_SHIFT);
    }
    cpu_m68k_set_sr(env, sr);
    sp = env->aregs[7];

    sp &= ~1;
    if (cs->exception_index == EXCP_ACCESS) {
        if (env->mmu.fault) {
            cpu_abort(cs, "DOUBLE MMU FAULT\n");
        }
        env->mmu.fault = true;
        /* push data 3 */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* push data 2 */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* push data 1 */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* write back 1 / push data 0 */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* write back 1 address */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* write back 2 data */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* write back 2 address */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* write back 3 data */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* write back 3 address */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, env->mmu.ar, MMU_KERNEL_IDX, 0);
        /* fault address */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, env->mmu.ar, MMU_KERNEL_IDX, 0);
        /* write back 1 status */
        sp -= 2;
        cpu_stw_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* write back 2 status */
        sp -= 2;
        cpu_stw_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* write back 3 status */
        sp -= 2;
        cpu_stw_mmuidx_ra(env, sp, 0, MMU_KERNEL_IDX, 0);
        /* special status word */
        sp -= 2;
        cpu_stw_mmuidx_ra(env, sp, env->mmu.ssw, MMU_KERNEL_IDX, 0);
        /* effective address */
        sp -= 4;
        cpu_stl_mmuidx_ra(env, sp, env->mmu.ar, MMU_KERNEL_IDX, 0);

        do_stack_frame(env, &sp, 7, oldsr, 0, retaddr);
        env->mmu.fault = false;
    } else if (cs->exception_index == EXCP_ADDRESS) {
        do_stack_frame(env, &sp, 2, oldsr, 0, retaddr);
    } else if (cs->exception_index == EXCP_ILLEGAL ||
               cs->exception_index == EXCP_DIV0 ||
               cs->exception_index == EXCP_CHK ||
               cs->exception_index == EXCP_TRAPCC ||
               cs->exception_index == EXCP_TRACE) {
        /* FIXME: addr is not only env->pc */
        do_stack_frame(env, &sp, 2, oldsr, env->pc, retaddr);
    } else if (is_hw && oldsr & SR_M &&
               cs->exception_index >= EXCP_SPURIOUS &&
               cs->exception_index <= EXCP_INT_LEVEL_7) {
        do_stack_frame(env, &sp, 0, oldsr, 0, retaddr);
        oldsr = sr;
        env->aregs[7] = sp;
        cpu_m68k_set_sr(env, sr &= ~SR_M);
        sp = env->aregs[7] & ~1;
        do_stack_frame(env, &sp, 1, oldsr, 0, retaddr);
    } else {
        do_stack_frame(env, &sp, 0, oldsr, 0, retaddr);
    }

    env->aregs[7] = sp;
    /* Jump to vector.  */
    env->pc = cpu_ldl_mmuidx_ra(env, env->vbr + vector, MMU_KERNEL_IDX, 0);
}

static void do_interrupt_all(CPUM68KState *env, int is_hw)
{
    if (m68k_feature(env, M68K_FEATURE_M68000)) {
        m68k_interrupt_all(env, is_hw);
        return;
    }
    cf_interrupt_all(env, is_hw);
}

void m68k_cpu_do_interrupt(CPUState *cs)
{
    M68kCPU *cpu = M68K_CPU(cs);
    CPUM68KState *env = &cpu->env;

    do_interrupt_all(env, 0);
}

static inline void do_interrupt_m68k_hardirq(CPUM68KState *env)
{
    do_interrupt_all(env, 1);
}

void m68k_cpu_transaction_failed(CPUState *cs, hwaddr physaddr, vaddr addr,
                                 unsigned size, MMUAccessType access_type,
                                 int mmu_idx, MemTxAttrs attrs,
                                 MemTxResult response, uintptr_t retaddr)
{
    M68kCPU *cpu = M68K_CPU(cs);
    CPUM68KState *env = &cpu->env;

    cpu_restore_state(cs, retaddr, true);

    if (m68k_feature(env, M68K_FEATURE_M68040)) {
        env->mmu.mmusr = 0;
        env->mmu.ssw |= M68K_ATC_040;
        /* FIXME: manage MMU table access error */
        env->mmu.ssw &= ~M68K_TM_040;
        if (env->sr & SR_S) { /* SUPERVISOR */
            env->mmu.ssw |= M68K_TM_040_SUPER;
        }
        if (access_type == MMU_INST_FETCH) { /* instruction or data */
            env->mmu.ssw |= M68K_TM_040_CODE;
        } else {
            env->mmu.ssw |= M68K_TM_040_DATA;
        }
        env->mmu.ssw &= ~M68K_BA_SIZE_MASK;
        switch (size) {
        case 1:
            env->mmu.ssw |= M68K_BA_SIZE_BYTE;
            break;
        case 2:
            env->mmu.ssw |= M68K_BA_SIZE_WORD;
            break;
        case 4:
            env->mmu.ssw |= M68K_BA_SIZE_LONG;
            break;
        }

        if (access_type != MMU_DATA_STORE) {
            env->mmu.ssw |= M68K_RW_040;
        }

        env->mmu.ar = addr;

        cs->exception_index = EXCP_ACCESS;
        cpu_loop_exit(cs);
    }
}

bool m68k_cpu_exec_interrupt(CPUState *cs, int interrupt_request)
{
    M68kCPU *cpu = M68K_CPU(cs);
    CPUM68KState *env = &cpu->env;

    if (interrupt_request & CPU_INTERRUPT_HARD
        && ((env->sr & SR_I) >> SR_I_SHIFT) < env->pending_level) {
        /*
         * Real hardware gets the interrupt vector via an IACK cycle
         * at this point.  Current emulated hardware doesn't rely on
         * this, so we provide/save the vector when the interrupt is
         * first signalled.
         */
        cs->exception_index = env->pending_vector;
        do_interrupt_m68k_hardirq(env);
        return true;
    }
    return false;
}

static void raise_exception_ra(CPUM68KState *env, int tt, uintptr_t raddr)
{
    CPUState *cs = env_cpu(env);

    cs->exception_index = tt;
    cpu_loop_exit_restore(cs, raddr);
}

static void raise_exception(CPUM68KState *env, int tt)
{
    raise_exception_ra(env, tt, 0);
}

void HELPER(raise_exception)(CPUM68KState *env, uint32_t tt)
{
    raise_exception(env, tt);
}

/*
 * What a model makes of the flags that the manual of the 68000 family leaves
 * open: at a division by zero, at the overflow of a division, and for CHK.
 * They are what the CPU tester of WinUAE has found on the chips. ColdFire's
 * manual leaves none open.
 */
typedef enum {
    FLAGS_COLDFIRE,
    FLAGS_68000,
    FLAGS_68020, /* and the 68030 */
    FLAGS_68040, /* and the 68060: most of them stay as they were */
} OpenFlags;

static OpenFlags open_flags(CPUM68KState *env)
{
    if (!m68k_feature(env, M68K_FEATURE_M68000)) {
        return FLAGS_COLDFIRE;
    }
    if (m68k_feature(env, M68K_FEATURE_M68040) ||
        m68k_feature(env, M68K_FEATURE_M68060)) {
        return FLAGS_68040;
    }
    return m68k_feature(env, M68K_FEATURE_M68020_ISA) ? FLAGS_68020
                                                      : FLAGS_68000;
}

/*
 * A trap that the 68000 family takes behind the instruction, which is ilen
 * bytes long: the PC is that of the next one. It is that of the instruction
 * before, and the flags are in their places.
 */
static void QEMU_NORETURN raise_trap_behind(CPUM68KState *env, int tt, int ilen)
{
    CPUState *cs = env_cpu(env);

    env->cc_op = CC_OP_FLAGS;
    env->pc += ilen;
    cs->exception_index = tt;
    cpu_loop_exit(cs);
}

/* num is the dividend, or its low half. */
static void QEMU_NORETURN divide_by_zero(CPUM68KState *env, bool sign,
                                         bool word, int32_t num, int ilen,
                                         uintptr_t raddr)
{
    OpenFlags model = open_flags(env);

    if (model == FLAGS_COLDFIRE) {
        /* A fault: it finds the PC and every register as they were. */
        raise_exception_ra(env, EXCP_DIV0, raddr);
    }
    cpu_restore_state(env_cpu(env), raddr, true);
    HELPER(flush_flags)(env, env->cc_op);
    if (model != FLAGS_68040) {
        if (sign) {
            env->cc_n = 0;
            env->cc_z = 0; /* set */
            if (word) {
                env->cc_v = 0;
            }
        } else {
            env->cc_n = word ? num >> 16 : num;
            env->cc_z = env->cc_n;
            env->cc_v = model == FLAGS_68020 ? -1 : 0;
        }
    }
    env->cc_c = 0;
    raise_trap_behind(env, EXCP_DIV0, ilen);
}

/*
 * The quotient does not fit: the registers stay as they were. n and z are
 * the flags of the 68020, z being zero where Z is set.
 */
static void divide_overflows(CPUM68KState *env, int32_t n, int32_t z)
{
    switch (open_flags(env)) {
    case FLAGS_COLDFIRE:
        env->cc_n = 0;
        env->cc_z = 1;
        break;
    case FLAGS_68000:
        env->cc_n = -1;
        env->cc_z = 1;
        break;
    case FLAGS_68020:
        env->cc_n = n;
        env->cc_z = z;
        break;
    case FLAGS_68040:
        /* The translator has stored what they are computed from. */
        HELPER(flush_flags)(env, env->cc_op);
        break;
    }
    env->cc_v = -1;
    env->cc_c = 0;
}

static void divide_done(CPUM68KState *env, int32_t quot)
{
    env->cc_z = quot;
    env->cc_n = quot;
    env->cc_v = 0;
    env->cc_c = 0;
}

void HELPER(divuw)(CPUM68KState *env, int destr, uint32_t den, int ilen)
{
    uint32_t num = env->dregs[destr];
    uint32_t quot, rem;

    if (den == 0) {
        divide_by_zero(env, false, true, num, ilen, GETPC());
    }
    quot = num / den;
    rem = num % den;

    if (quot > 0xffff) {
        divide_overflows(env, num, 1);
        return;
    }
    env->dregs[destr] = deposit32(quot, 16, 16, rem);
    divide_done(env, (int16_t)quot);
}

void HELPER(divsw)(CPUM68KState *env, int destr, int32_t den, int ilen)
{
    int32_t num = env->dregs[destr];
    uint32_t quot, rem;

    if (den == 0) {
        divide_by_zero(env, true, true, num, ilen, GETPC());
    }
    if (den == -1 && num == INT32_MIN) {
        /* An overflow, at which the host's own division would trap. */
        quot = num;
        rem = 0;
    } else {
        quot = num / den;
        rem = num % den;
    }

    if (quot != (int16_t)quot) {
        uint32_t n = num < 0 ? -(uint32_t)num : num;
        uint32_t d = den < 0 ? -(uint32_t)den : den;

        /* The 68020 has given up, or looks at a byte of the quotient. */
        if (n >> 16 >= d) {
            divide_overflows(env, 0, 1);
        } else {
            divide_overflows(env, (int8_t)(n / d), (int8_t)(n / d));
        }
        return;
    }
    env->dregs[destr] = deposit32(quot, 16, 16, rem);
    divide_done(env, (int16_t)quot);
}

/* The results of a division whose quotient fits */
static void set_quot_rem(CPUM68KState *env, int numr, int regr, uint32_t quot,
                         uint32_t rem)
{
    if (m68k_feature(env, M68K_FEATURE_CF_ISA_A)) {
        /* One of the two: DIVU and DIVS, or REMU and REMS */
        env->dregs[regr] = numr == regr ? quot : rem;
    } else {
        /* The quotient stays if both go to the same register. */
        env->dregs[regr] = rem;
        env->dregs[numr] = quot;
    }
    divide_done(env, quot);
}

void HELPER(divul)(CPUM68KState *env, int numr, int regr, uint32_t den,
                   int ilen)
{
    uint32_t num = env->dregs[numr];

    if (den == 0) {
        divide_by_zero(env, false, false, num, ilen, GETPC());
    }
    set_quot_rem(env, numr, regr, num / den, num % den);
}

void HELPER(divsl)(CPUM68KState *env, int numr, int regr, int32_t den, int ilen)
{
    int32_t num = env->dregs[numr];

    if (den == 0) {
        divide_by_zero(env, true, false, num, ilen, GETPC());
    }
    if (den == -1 && num == INT32_MIN) {
        /* The host's own division would trap. */
        divide_overflows(env, num, num);
        return;
    }
    set_quot_rem(env, numr, regr, num / den, num % den);
}

void HELPER(divull)(CPUM68KState *env, int numr, int regr, uint32_t den,
                    int ilen)
{
    uint64_t num = deposit64(env->dregs[numr], 32, 32, env->dregs[regr]);
    uint64_t quot;

    if (den == 0) {
        divide_by_zero(env, false, false, num, ilen, GETPC());
    }
    quot = num / den;
    if (quot > 0xffffffffULL) {
        divide_overflows(env, num, num);
        return;
    }
    set_quot_rem(env, numr, regr, quot, num % den);
}

void HELPER(divsll)(CPUM68KState *env, int numr, int regr, int32_t den,
                    int ilen)
{
    int64_t num = deposit64(env->dregs[numr], 32, 32, env->dregs[regr]);
    int64_t quot;
    int32_t rem;

    if (den == 0) {
        divide_by_zero(env, true, false, num, ilen, GETPC());
    }
    if (den == -1 && num == INT64_MIN) {
        /* An overflow, at which the host's own division would trap. */
        quot = num;
        rem = 0;
    } else {
        quot = num / den;
        rem = num % den;
    }

    if (quot != (int32_t)quot) {
        int32_t high = num >> 32;
        int32_t low = num;

        if (high == 0) {
            divide_overflows(env, 0, 0);
        } else if (high < 0 && den < 0 && high > den) {
            divide_overflows(env, 0, 1);
        } else {
            divide_overflows(env, low ? low ^ high : 0, low);
        }
        return;
    }
    set_quot_rem(env, numr, regr, quot, rem);
}

/* We're executing in a serial context -- no need to be atomic.  */
/* An instruction with several stores: a fault at a later one has it start
 * over, and must find memory as it was. So all are checked before the first.
 * The operand is not longer than a page. */
static void check_store(CPUM68KState *env, uint32_t addr, int size,
                        uintptr_t ra)
{
    const int mmu_idx = cpu_mmu_index(env, false);
    const int size1 = MIN(size, (int)-(addr | TARGET_PAGE_MASK));

    probe_write(env, addr, size1, mmu_idx, ra);
    if (size1 < size) {
        probe_write(env, addr + size1, size - size1, mmu_idx, ra);
    }
}

void HELPER(cas2w)(CPUM68KState *env, uint32_t regs, uint32_t a1, uint32_t a2)
{
    uint32_t Dc1 = extract32(regs, 9, 3);
    uint32_t Dc2 = extract32(regs, 6, 3);
    uint32_t Du1 = extract32(regs, 3, 3);
    uint32_t Du2 = extract32(regs, 0, 3);
    int16_t c1 = env->dregs[Dc1];
    int16_t c2 = env->dregs[Dc2];
    int16_t u1 = env->dregs[Du1];
    int16_t u2 = env->dregs[Du2];
    int16_t l1, l2;
    uintptr_t ra = GETPC();

    l1 = cpu_lduw_data_ra(env, a1, ra);
    l2 = cpu_lduw_data_ra(env, a2, ra);
    if (l1 == c1 && l2 == c2) {
        check_store(env, a2, 2, ra);
        cpu_stw_data_ra(env, a1, u1, ra);
        cpu_stw_data_ra(env, a2, u2, ra);
    }

    if (c1 != l1) {
        env->cc_n = l1;
        env->cc_v = c1;
    } else {
        env->cc_n = l2;
        env->cc_v = c2;
    }
    env->cc_op = CC_OP_CMPW;
    /* One register for both gets the first operand. */
    env->dregs[Dc2] = deposit32(env->dregs[Dc2], 0, 16, l2);
    env->dregs[Dc1] = deposit32(env->dregs[Dc1], 0, 16, l1);
}

static void do_cas2l(CPUM68KState *env, uint32_t regs, uint32_t a1, uint32_t a2,
                     bool parallel)
{
    uint32_t Dc1 = extract32(regs, 9, 3);
    uint32_t Dc2 = extract32(regs, 6, 3);
    uint32_t Du1 = extract32(regs, 3, 3);
    uint32_t Du2 = extract32(regs, 0, 3);
    uint32_t c1 = env->dregs[Dc1];
    uint32_t c2 = env->dregs[Dc2];
    uint32_t u1 = env->dregs[Du1];
    uint32_t u2 = env->dregs[Du2];
    uint32_t l1, l2;
    uintptr_t ra = GETPC();
#if defined(CONFIG_ATOMIC64)
    int mmu_idx = cpu_mmu_index(env, 0);
    TCGMemOpIdx oi;
#endif

    if (parallel) {
        /* We're executing in a parallel context -- must be atomic.  */
#ifdef CONFIG_ATOMIC64
        uint64_t c, u, l;
        if ((a1 & 7) == 0 && a2 == a1 + 4) {
            c = deposit64(c2, 32, 32, c1);
            u = deposit64(u2, 32, 32, u1);
            oi = make_memop_idx(MO_BEQ, mmu_idx);
            l = helper_atomic_cmpxchgq_be_mmu(env, a1, c, u, oi, ra);
            l1 = l >> 32;
            l2 = l;
        } else if ((a2 & 7) == 0 && a1 == a2 + 4) {
            c = deposit64(c1, 32, 32, c2);
            u = deposit64(u1, 32, 32, u2);
            oi = make_memop_idx(MO_BEQ, mmu_idx);
            l = helper_atomic_cmpxchgq_be_mmu(env, a2, c, u, oi, ra);
            l2 = l >> 32;
            l1 = l;
        } else
#endif
        {
            /* Tell the main loop we need to serialize this insn.  */
            cpu_loop_exit_atomic(env_cpu(env), ra);
        }
    } else {
        /* We're executing in a serial context -- no need to be atomic.  */
        l1 = cpu_ldl_data_ra(env, a1, ra);
        l2 = cpu_ldl_data_ra(env, a2, ra);
        if (l1 == c1 && l2 == c2) {
            check_store(env, a2, 4, ra);
            cpu_stl_data_ra(env, a1, u1, ra);
            cpu_stl_data_ra(env, a2, u2, ra);
        }
    }

    if (c1 != l1) {
        env->cc_n = l1;
        env->cc_v = c1;
    } else {
        env->cc_n = l2;
        env->cc_v = c2;
    }
    env->cc_op = CC_OP_CMPL;
    env->dregs[Dc2] = l2;
    env->dregs[Dc1] = l1;
}

void HELPER(cas2l)(CPUM68KState *env, uint32_t regs, uint32_t a1, uint32_t a2)
{
    do_cas2l(env, regs, a1, a2, false);
}

void HELPER(cas2l_parallel)(CPUM68KState *env, uint32_t regs, uint32_t a1,
                            uint32_t a2)
{
    do_cas2l(env, regs, a1, a2, true);
}

/*
 * The state frames of FSAVE and FRESTORE, with what a program does not see of
 * the FPU otherwise. No instruction is ever in progress here, so the unit is
 * idle, or as the last null frame has left it. The 68020 and 68030 have a
 * 68882 as their coprocessor. M68000PRM, B.3; MC68040UM, 9.8; MC68060UM, 6.7;
 * MCF5475RM, 6.6.2.
 */
enum {
    FPU_NULL = 0x00,         /* in the byte that the model has the format in */
    FPU_IDLE_68882 = 0x1f38, /* the version, and the bytes that follow */
    FPU_IDLE_68040 = 0x4100,
    FPU_IDLE_68060 = 0x60,
    FPU_EXCP_68060 = 0xe0,
    FPU_IDLE_COLDFIRE = 0x05,
    FPU_EXCP_COLDFIRE = 0xe5,

    FPU_FRAME_WORDS = 15, /* the longest */
};

/* The format of a ColdFire's frame and the vector in it: that of the enabled
 * exception with the highest priority that FPSR has */
static uint32_t coldfire_fpu_format(CPUM68KState *env)
{
    static const struct {
        uint16_t bit;
        uint8_t vector;
    } exceptions[] = {
        {0x8000, 0}, /* BSUN */
        {0x4000, 6}, /* INAN */
        {0x0100, 7}, /* IDE */
        {0x2000, 4}, /* OPERR */
        {0x1000, 5}, /* OVFL */
        {0x0800, 3}, /* UNFL */
        {0x0400, 2}, /* DZ */
        {0x0200, 1}, /* INEX */
    };
    const uint32_t pending = env->fpsr & env->fpcr;

    for (int i = 0; i < ARRAY_SIZE(exceptions); i++) {
        if (pending & exceptions[i].bit) {
            return FPU_EXCP_COLDFIRE << 8 | exceptions[i].vector;
        }
    }
    return FPU_IDLE_COLDFIRE << 8;
}

/* Makes the frame and returns its length in long words. */
static int fpu_state_frame(CPUM68KState *env, uint32_t *frame)
{
    const bool null = env->tb_flags & TB_FLAGS_FPU_NULL;

    memset(frame, 0, FPU_FRAME_WORDS * sizeof(*frame));
    if (!m68k_feature(env, M68K_FEATURE_M68000)) {
        if (!null) {
            frame[0] = coldfire_fpu_format(env) << 16 | env->fpcr;
            frame[3] = cpu_m68k_get_fpsr(env);
        }
        return 4;
    }
    if (m68k_feature(env, M68K_FEATURE_M68060)) {
        if (env->tb_flags & TB_FLAGS_FPU_PENDING) {
            memcpy(frame, env->fpu_frame, sizeof(env->fpu_frame));
        } else if (!null) {
            frame[0] = FPU_IDLE_68060 << 8;
        }
        return 3;
    }
    if (null) {
        return 1;
    }
    if (m68k_feature(env, M68K_FEATURE_M68040)) {
        frame[0] = (uint32_t)FPU_IDLE_68040 << 16;
        return 1;
    }
    frame[0] = (uint32_t)FPU_IDLE_68882 << 16;
    frame[14] = 0x08000000; /* BIU flags: no exception is pending */
    return 15;
}

/* Stores the frame, below addr if the mode is -(An), and returns its
 * address. */
uint32_t HELPER(fsave)(CPUM68KState *env, uint32_t addr, uint32_t below)
{
    uint32_t frame[FPU_FRAME_WORDS];
    const int words = fpu_state_frame(env, frame);
    uintptr_t ra = GETPC();

    if (below) {
        addr -= words * 4;
    }
    check_store(env, addr, words * 4, ra);
    for (int i = 0; i < words; i++) {
        cpu_stl_data_ra(env, addr + i * 4, frame[i], ra);
    }
    env->tb_flags &= ~TB_FLAGS_FPU_PENDING;
    if (!m68k_feature(env, M68K_FEATURE_M68000)) {
        cpu_m68k_set_fpcr(env, 0);
    }
    return addr;
}

/* Loads a frame and returns the address behind it. */
uint32_t HELPER(frestore)(CPUM68KState *env, uint32_t addr)
{
    uintptr_t ra = GETPC();
    const bool coldfire = !m68k_feature(env, M68K_FEATURE_M68000);
    const bool is_060 = m68k_feature(env, M68K_FEATURE_M68060);
    const bool is_040 = m68k_feature(env, M68K_FEATURE_M68040);
    uint32_t frame[FPU_FRAME_WORDS];
    uint32_t format;
    bool null, known;
    int words;

    frame[0] = cpu_ldl_data_ra(env, addr, ra);
    if (coldfire) {
        format = frame[0] >> 24;
        known = format == FPU_IDLE_COLDFIRE || format == FPU_EXCP_COLDFIRE;
        words = 4;
    } else if (is_060) {
        format = frame[0] >> 8 & 0xff;
        known = format == FPU_IDLE_68060 || format == FPU_EXCP_68060;
        words = 3;
    } else {
        format = frame[0] >> 24;
        known = frame[0] >> 16 == (is_040 ? FPU_IDLE_68040 : FPU_IDLE_68882);
        words = format == FPU_NULL || is_040 ? 1 : 15;
    }
    null = format == FPU_NULL;
    if (!null && !known) {
        /* So are the frames of an unfinished instruction, that a 68040 and a
         * 68882 have too: none comes from here. */
        format_error(env, ra);
    }
    for (int i = 1; i < words && !null; i++) {
        frame[i] = cpu_ldl_data_ra(env, addr + i * 4, ra);
    }

    if (null) {
        cpu_m68k_reset_fpu(env);
        return addr + words * 4;
    }
    env->tb_flags &= ~(TB_FLAGS_FPU_NULL | TB_FLAGS_FPU_PENDING);
    if (coldfire) {
        cpu_m68k_set_fpcr(env, frame[0]);
        cpu_m68k_set_fpsr(env, frame[3]);
    } else if (is_060 && format == FPU_EXCP_68060) {
        env->tb_flags |= TB_FLAGS_FPU_PENDING;
        memcpy(env->fpu_frame, frame, sizeof(env->fpu_frame));
    }
    return addr + words * 4;
}

/* The exception that FRESTORE has left, at the next instruction of the FPU */
void HELPER(raise_fpu_pending)(CPUM68KState *env)
{
    raise_exception(env, EXCP_FP_BSUN + (env->fpu_frame[0] & 7));
}

struct bf_data {
    uint32_t addr;
    uint32_t bofs;
    uint32_t blen;
    uint32_t len;
};

static struct bf_data bf_prep(uint32_t addr, int32_t ofs, uint32_t len)
{
    int bofs, blen;

    /* Bound length; map 0 to 32.  */
    len = ((len - 1) & 31) + 1;

    /* Note that ofs is signed.  */
    addr += ofs / 8;
    bofs = ofs % 8;
    if (bofs < 0) {
        bofs += 8;
        addr -= 1;
    }

    /*
     * Compute the number of bytes required (minus one) to
     * satisfy the bitfield.
     */
    blen = (bofs + len - 1) / 8;

    /*
     * Canonicalize the bit offset for data loaded into a 64-bit big-endian
     * word.  For the cases where BLEN is not a power of 2, adjust ADDR so
     * that we can use the next power of two sized load without crossing a
     * page boundary, unless the field itself crosses the boundary.
     */
    switch (blen) {
    case 0:
        bofs += 56;
        break;
    case 1:
        bofs += 48;
        break;
    case 2:
        if (addr & 1) {
            bofs += 8;
            addr -= 1;
        }
        /* fallthru */
    case 3:
        bofs += 32;
        break;
    case 4:
        if (addr & 3) {
            bofs += 8 * (addr & 3);
            addr &= -4;
        }
        break;
    default:
        g_assert_not_reached();
    }

    return (struct bf_data){
        .addr = addr,
        .bofs = bofs,
        .blen = blen,
        .len = len,
    };
}

static uint64_t bf_load(CPUM68KState *env, uint32_t addr, int blen,
                        uintptr_t ra)
{
    switch (blen) {
    case 0:
        return cpu_ldub_data_ra(env, addr, ra);
    case 1:
        return cpu_lduw_data_ra(env, addr, ra);
    case 2:
    case 3:
        return cpu_ldl_data_ra(env, addr, ra);
    case 4:
        return cpu_ldq_data_ra(env, addr, ra);
    default:
        // g_assert_not_reached();
        return 0;
    }
}

static void bf_store(CPUM68KState *env, uint32_t addr, int blen,
                     uint64_t data, uintptr_t ra)
{
    switch (blen) {
    case 0:
        cpu_stb_data_ra(env, addr, data, ra);
        break;
    case 1:
        cpu_stw_data_ra(env, addr, data, ra);
        break;
    case 2:
    case 3:
        cpu_stl_data_ra(env, addr, data, ra);
        break;
    case 4:
        cpu_stq_data_ra(env, addr, data, ra);
        break;
    default:
        g_assert_not_reached();
    }
}

uint32_t HELPER(bfexts_mem)(CPUM68KState *env, uint32_t addr,
                            int32_t ofs, uint32_t len)
{
    uintptr_t ra = GETPC();
    struct bf_data d = bf_prep(addr, ofs, len);
    uint64_t data = bf_load(env, d.addr, d.blen, ra);

    return (int64_t)(data << d.bofs) >> (64 - d.len);
}

uint64_t HELPER(bfextu_mem)(CPUM68KState *env, uint32_t addr,
                            int32_t ofs, uint32_t len)
{
    uintptr_t ra = GETPC();
    struct bf_data d = bf_prep(addr, ofs, len);
    uint64_t data = bf_load(env, d.addr, d.blen, ra);

    /*
     * Put CC_N at the top of the high word; put the zero-extended value
     * at the bottom of the low word.
     */
    data <<= d.bofs;
    data >>= 64 - d.len;
    data |= data << (64 - d.len);

    return data;
}

uint32_t HELPER(bfins_mem)(CPUM68KState *env, uint32_t addr, uint32_t val,
                           int32_t ofs, uint32_t len)
{
    uintptr_t ra = GETPC();
    struct bf_data d = bf_prep(addr, ofs, len);
    uint64_t data = bf_load(env, d.addr, d.blen, ra);
#ifdef _MSC_VER
    uint64_t mask = 0xffffffffffffffffULL << (64 - d.len) >> d.bofs;
#else
    uint64_t mask = -1ull << (64 - d.len) >> d.bofs;
#endif

    data = (data & ~mask) | (((uint64_t)val << (64 - d.len)) >> d.bofs);

    bf_store(env, d.addr, d.blen, data, ra);

    /* The field at the top of the word is also CC_N for CC_OP_LOGIC.  */
    return val << (32 - d.len);
}

uint32_t HELPER(bfchg_mem)(CPUM68KState *env, uint32_t addr,
                           int32_t ofs, uint32_t len)
{
    uintptr_t ra = GETPC();
    struct bf_data d = bf_prep(addr, ofs, len);
    uint64_t data = bf_load(env, d.addr, d.blen, ra);
#ifdef _MSC_VER
    uint64_t mask = 0xffffffffffffffffULL << (64 - d.len) >> d.bofs;
#else
    uint64_t mask = -1ull << (64 - d.len) >> d.bofs;
#endif

    bf_store(env, d.addr, d.blen, data ^ mask, ra);

    return ((data & mask) << d.bofs) >> 32;
}

uint32_t HELPER(bfclr_mem)(CPUM68KState *env, uint32_t addr,
                           int32_t ofs, uint32_t len)
{
    uintptr_t ra = GETPC();
    struct bf_data d = bf_prep(addr, ofs, len);
    uint64_t data = bf_load(env, d.addr, d.blen, ra);
#ifdef _MSC_VER
    uint64_t mask = 0xffffffffffffffffULL << (64 - d.len) >> d.bofs;
#else
    uint64_t mask = -1ull << (64 - d.len) >> d.bofs;
#endif

    bf_store(env, d.addr, d.blen, data & ~mask, ra);

    return ((data & mask) << d.bofs) >> 32;
}

uint32_t HELPER(bfset_mem)(CPUM68KState *env, uint32_t addr,
                           int32_t ofs, uint32_t len)
{
    uintptr_t ra = GETPC();
    struct bf_data d = bf_prep(addr, ofs, len);
    uint64_t data = bf_load(env, d.addr, d.blen, ra);
#ifdef _MSC_VER
    uint64_t mask = 0xffffffffffffffffULL << (64 - d.len) >> d.bofs;
#else
    uint64_t mask = -1ull << (64 - d.len) >> d.bofs;
#endif

    bf_store(env, d.addr, d.blen, data | mask, ra);

    return ((data & mask) << d.bofs) >> 32;
}

uint32_t HELPER(bfffo_reg)(uint32_t n, uint32_t ofs, uint32_t len)
{
    return (n ? clz32(n) : len) + ofs;
}

uint64_t HELPER(bfffo_mem)(CPUM68KState *env, uint32_t addr,
                           int32_t ofs, uint32_t len)
{
    uintptr_t ra = GETPC();
    struct bf_data d = bf_prep(addr, ofs, len);
    uint64_t data = bf_load(env, d.addr, d.blen, ra);
#ifdef _MSC_VER
    uint64_t mask = 0xffffffffffffffffULL << (64 - d.len) >> d.bofs;
#else
    uint64_t mask = -1ull << (64 - d.len) >> d.bofs;
#endif
    uint64_t n = (data & mask) << d.bofs;
    uint32_t ffo = helper_bfffo_reg(n >> 32, ofs, d.len);

    /*
     * Return FFO in the low word and N in the high word.
     * Note that because of MASK and the shift, the low word
     * is already zero.
     */
    return n | ffo;
}

/* The operands of CHK.W are in the high halves. */
void HELPER(chk)(CPUM68KState *env, int32_t val, int32_t ub, int ilen)
{
    bool trap = val < 0 || val > ub;

    /*
     * From the specs:
     *   X: Not affected, C,V,Z: Undefined,
     *   N: Set if val < 0; cleared if val > ub, undefined otherwise
     */
    switch (open_flags(env)) {
    default:
        /* The 68000: as a test of val */
        env->cc_n = val;
        env->cc_z = val;
        env->cc_v = 0;
        env->cc_c = 0;
        break;
    case FLAGS_68020:
        env->cc_n = val;
        env->cc_z = val;
        /* That of ub - val */
        env->cc_v = trap ? (ub ^ val) & (ub ^ ((uint32_t)ub - val)) : 0;
        env->cc_c = trap && (ub >= 0 || (val < 0 && val > ub));
        break;
    case FLAGS_68040:
        if (m68k_feature(env, M68K_FEATURE_M68060)) {
            env->cc_n = trap ? val : 0;
        } else {
            env->cc_n = val;
            env->cc_c = trap && (ub >= 0 || (val < 0 && val > ub));
        }
        break;
    }

    if (trap) {
        /* The PC of the instruction */
        cpu_restore_state(env_cpu(env), GETPC(), true);
        raise_trap_behind(env, EXCP_CHK, ilen);
    }
}

void HELPER(chk2)(CPUM68KState *env, int32_t val, int32_t lb, int32_t ub,
                  int ilen)
{
    /*
     * From the specs:
     *   X: Not affected, N,V: Undefined,
     *   Z: Set if val is equal to lb or ub
     *   C: Set if val < lb or val > ub, cleared otherwise
     * We implement here values found from a real MC68040:
     *   X,N,V: Not affected
     *   Z: Set if val is equal to lb or ub
     *   C: if lb <= ub: set if val < lb or val > ub, cleared otherwise
     *      if lb > ub: set if val > ub and val < lb, cleared otherwise
     */
    env->cc_z = val != lb && val != ub;
    env->cc_c = lb <= ub ? val < lb || val > ub : val > ub && val < lb;

    if (env->cc_c) {
        /* The PC of the instruction */
        cpu_restore_state(env_cpu(env), GETPC(), true);
        raise_trap_behind(env, EXCP_CHK, ilen);
    }
}

void HELPER(cmp2)(CPUM68KState *env, int32_t val, int32_t lb, int32_t ub)
{
    /* The flags of CHK2 (above), without the exception */
    env->cc_z = val != lb && val != ub;
    env->cc_c = lb <= ub ? val < lb || val > ub : val > ub && val < lb;
}
