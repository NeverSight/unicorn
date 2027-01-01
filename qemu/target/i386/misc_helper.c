/*
 *  x86 misc helpers
 *
 *  Copyright (c) 2003 Fabrice Bellard
 * Modified by NeverD contributors, 2026-12-22: counted x86 execution and
 * MSR instruction hooks.
 * Modified by NeverD contributors, 2026-12-23: MSR accesses for the register
 * API, which report a fault instead of raising it.
 * Modified by NeverD contributors, 2026-12-24: the FS and GS bases are
 * canonical addresses; CR8 reads back and refuses its reserved bits.
 * Modified by NeverD contributors, 2026-12-25: every hook of an instruction
 * is called, also behind one that stops the run, and any can skip it.
 * Modified by NeverD contributors, 2026-12-28: the base and the limit of the
 * code segment: EIP of a block; the values of CR0, CR3, CR4, EFER and other
 * MSRs that a processor refuses, and the entries that PAE paging loads with
 * CR3; CR4.UMIP keeps SGDT, SIDT, SLDT, SMSW and STR from programs; PAUSE
 * needs no helper, HLT ends the instruction; intercepts of control registers
 * come behind the faults of the value; selective writes of CR0; VM_HSAVE_PA
 * takes only the address of a page.
 * Modified by NeverD contributors, 2026-12-29: respect pending code changes
 * in counted block callbacks.
 * Modified by NeverD contributors, 2027-01-01: retain the block caller
 * across an outlined callback.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "exec/helper-proto.h"
#include "exec/exec-all.h"
#include "exec/cpu_ldst.h"
#include "exec/ioport.h"
#include "qemu/host-utils.h"

#include "uc_priv.h"
#include "tcg/tcg-apple-jit.h"
#include "uc_trace.h"

/* The count leaves out a halt at the run's end. */
static QEMU_NOINLINE void x86_count_block_icount(CPUX86State *env,
                                                 const TranslationBlock *tb,
                                                 uintptr_t retaddr)
{
    uc_engine *uc = env->uc;

    env->eip = x86_code_offset(tb->pc, tb->cs_base);
    uc_dispatch_trace(uc, UC_HOOK_BLOCK_ICOUNT_IDX, tb->pc,
                      tb->icount - ((tb_cflags(tb) & CF_UC_EXIT) != 0),
                      retaddr);
    if (cpu_loop_exit_requested(uc->cpu) && !uc_smc_waits(uc)) {
        helper_check_stop(env);
    }
}

/* Called on every entry, including direct chains. A cached TB can exceed
 * the final allowance. Redispatch only that tail with an exact count key.
 * Blocks translated while a UC_HOOK_BLOCK_ICOUNT hook is installed call
 * the variant that also reports instruction counts; adding or deleting
 * such a hook retranslates the blocks it covers. */
static inline QEMU_ALWAYS_INLINE void x86_count_block(CPUX86State *env,
                                                      void *opaque,
                                                      bool icount)
{
    const TranslationBlock *tb = opaque;
    uc_engine *uc = env->uc;
    size_t left = uc->emu_count - uc->emu_counter;
    const uintptr_t retaddr = GETPC();

    uc_keep_caller(retaddr);
    if (likely(left >= tb->icount)) {
        /* Do not charge the block if its observer stops or redirects
         * execution. A shorter retry must report its own byte length. */
        if (uc->hook_mask & UC_HOOK_BIT(BLOCK)) {
            env->eip = x86_code_offset(tb->pc, tb->cs_base);
            uc_dispatch_trace(uc, UC_HOOK_BLOCK_IDX, tb->pc, tb->size,
                              retaddr);
            if (cpu_loop_exit_requested(uc->cpu) && !uc_smc_waits(uc)) {
                helper_check_stop(env);
            }
        }
        if (icount && (uc->hook_mask & UC_HOOK_BIT(BLOCK_ICOUNT))) {
            x86_count_block_icount(env, tb, retaddr);
        }
        uc->emu_counter += tb->icount;
        return;
    }

    env->eip = x86_code_offset(tb->pc, tb->cs_base);
    if (!left) {
        uc->cpu->exception_index = EXCP_HLT;
        cpu_loop_exit(uc->cpu);
    }
    uc->cpu->cflags_next_tb = curr_cflags() | (uint32_t)left;
    cpu_loop_exit_noexc(uc->cpu);
}

void helper_x86_count_block(CPUX86State *env, void *opaque)
{
    x86_count_block(env, opaque, false);
}

void helper_x86_count_block_icount(CPUX86State *env, void *opaque)
{
    x86_count_block(env, opaque, true);
}

void helper_outb(CPUX86State *env, uint32_t port, uint32_t data)
{
// #ifdef UNICORN_ARCH_POSTFIX
//     glue(address_space_stb, UNICORN_ARCH_POSTFIX)(env->uc, &env->uc->address_space_io, port, data & 0xff,
// #else
//     address_space_stb(env->uc, &env->uc->address_space_io, port, data & 0xff,
// #endif
//                       cpu_get_mem_attrs(env), NULL);
    return cpu_outb(env->uc, port, data, GETPC());
}

target_ulong helper_inb(CPUX86State *env, uint32_t port)
{
// #ifdef UNICORN_ARCH_POSTFIX
//     return glue(address_space_ldub, UNICORN_ARCH_POSTFIX)(env->uc, &env->uc->address_space_io, port,
// #else
//     return address_space_ldub(env->uc, &env->uc->address_space_io, port,
// #endif
//                               cpu_get_mem_attrs(env), NULL);
    return cpu_inb(env->uc, port, GETPC());
}

void helper_outw(CPUX86State *env, uint32_t port, uint32_t data)
{
// #ifdef UNICORN_ARCH_POSTFIX
//     glue(address_space_stw, UNICORN_ARCH_POSTFIX)(env->uc, &env->uc->address_space_io, port, data & 0xffff,
// #else
//     address_space_stw(env->uc, &env->uc->address_space_io, port, data & 0xffff,
// #endif
//                       cpu_get_mem_attrs(env), NULL);
    return cpu_outw(env->uc, port, data, GETPC());
}

target_ulong helper_inw(CPUX86State *env, uint32_t port)
{
// #ifdef UNICORN_ARCH_POSTFIX
//     return glue(address_space_lduw, UNICORN_ARCH_POSTFIX)(env->uc, &env->uc->address_space_io, port,
// #else
//     return address_space_lduw(env->uc, &env->uc->address_space_io, port,
// #endif
//                               cpu_get_mem_attrs(env), NULL);
    return cpu_inw(env->uc, port, GETPC());
}

void helper_outl(CPUX86State *env, uint32_t port, uint32_t data)
{
// #ifdef UNICORN_ARCH_POSTFIX
//     glue(address_space_stl, UNICORN_ARCH_POSTFIX)(env->uc, &env->uc->address_space_io, port, data,
// #else
//     address_space_stl(env->uc, &env->uc->address_space_io, port, data,
// #endif
//                       cpu_get_mem_attrs(env), NULL);
    return cpu_outl(env->uc, port, data, GETPC());
}

target_ulong helper_inl(CPUX86State *env, uint32_t port)
{
// #ifdef UNICORN_ARCH_POSTFIX
//     return glue(address_space_ldl, UNICORN_ARCH_POSTFIX)(env->uc, &env->uc->address_space_io, port,
// #else
//     return address_space_ldl(env->uc, &env->uc->address_space_io, port,
// #endif
//                              cpu_get_mem_attrs(env), NULL);
    return cpu_inl(env->uc, port, GETPC());
}

void helper_into(CPUX86State *env, int next_eip_addend)
{
    int eflags;

    eflags = cpu_cc_compute_all(env, CC_OP);
    if (eflags & CC_O) {
        raise_interrupt(env, EXCP04_INTO, 1, 0, next_eip_addend);
    }
}

/* Unicorn: calls the hooks of the instruction INSN. The answer is whether one
 * of them has taken its place, so that it is not executed. */
static bool x86_insn_hooked(CPUX86State *env, int insn, uintptr_t retaddr)
{
    uc_engine *uc = env->uc;
    const target_ulong pc = env->eip;
    struct hook *hook;
    bool hooked = false, synced = false;
    HOOK_FOREACH_VAR_DECLARE;

    HOOK_FOREACH(uc, hook, UC_HOOK_INSN) {
        int skip;

        if (hook->insn != insn || !HOOK_BOUND_CHECK(hook, pc)) {
            continue;
        }
        if (!synced && !uc->skip_sync_pc_on_exit && retaddr) {
            cpu_restore_state(uc->cpu, retaddr, false);
            synced = true;
        }
        JIT_CALLBACK_GUARD_VAR(
            skip, ((uc_cb_insn_cpuid_t)hook->callback)(uc, hook->user_data));
        hooked |= skip != 0;
    }
    return hooked;
}

void helper_cpuid(CPUX86State *env)
{
    uint32_t eax, ebx, ecx, edx;

    cpu_svm_check_intercept_param(env, SVM_EXIT_CPUID, 0, GETPC());

    if (!x86_insn_hooked(env, UC_X86_INS_CPUID, GETPC())) {
        cpu_x86_cpuid(env, (uint32_t)env->regs[R_EAX], (uint32_t)env->regs[R_ECX],
                    &eax, &ebx, &ecx, &edx);
        env->regs[R_EAX] = eax;
        env->regs[R_EBX] = ebx;
        env->regs[R_ECX] = ecx;
        env->regs[R_EDX] = edx;
    }
}

target_ulong helper_read_crN(CPUX86State *env, int reg)
{
    target_ulong val;

    cpu_svm_check_intercept_param(env, SVM_EXIT_READ_CR0 + reg, 0, GETPC());
    switch (reg) {
    default:
        val = env->cr[reg];
        break;
    case 8:
        /* No interrupt controller here: the task priority is what was
         * written. */
        val = env->v_tpr;
        break;
    }
    return val;
}

/*
 * What follows are the writes of a program to CR0, CR3 and CR4: a value that
 * the processor refuses raises #GP(0) and changes nothing. The register API
 * writes through cpu_x86_update_cr*() alone, which take any value.
 */

/*
 * With PAE paging outside long mode the processor reads the four entries of
 * the page-directory-pointer table when CR3 is loaded, and when CR0 or CR4
 * changes in a flag that paging depends on. An entry that is present must
 * have no reserved bit set. Here every walk of the tables reads its entry
 * again, which leaves the check. Nested paging reads them at the walk, too.
 */
static bool x86_pdptes_ok(CPUX86State *env, target_ulong cr3)
{
    const uint64_t reserved =
        PG_HI_USER_MASK | PG_NX_MASK | 0x1e6 |
        (PG_ADDRESS_MASK & ~MAKE_64BIT_MASK(0, env_archcpu(env)->phys_bits));
    const hwaddr table = (uint32_t)cr3 & ~0x1fU;
    int i;

    if (env->hflags2 & HF2_NPT_MASK) {
        return true;
    }
    for (i = 0; i < 4; i++) {
        const uint64_t entry =
            x86_ldq_phys(env_cpu(env), (table + 8 * i) & x86_get_a20_mask(env));

        if ((entry & PG_PRESENT_MASK) && (entry & reserved)) {
            return false;
        }
    }
    return true;
}

static void x86_write_cr0(CPUX86State *env, target_ulong value,
                          uintptr_t retaddr)
{
    const uint32_t old_cr0 = env->cr[0];
    /* A reserved bit is ignored below bit 32, and refused above. */
    uint32_t cr0 =
        value & (CR0_PE_MASK | CR0_MP_MASK | CR0_EM_MASK | CR0_TS_MASK |
                 CR0_ET_MASK | CR0_NE_MASK | CR0_WP_MASK | CR0_AM_MASK |
                 CR0_NW_MASK | CR0_CD_MASK | CR0_PG_MASK);

    if (value != (uint32_t)value ||
        (cr0 & (CR0_PG_MASK | CR0_PE_MASK)) == CR0_PG_MASK ||
        (cr0 & (CR0_NW_MASK | CR0_CD_MASK)) == CR0_NW_MASK) {
        goto refused;
    }
    /* 64-bit code can leave neither paging nor protected mode. */
    if ((env->hflags & HF_CS64_MASK) &&
        (!(cr0 & CR0_PE_MASK) || (old_cr0 & ~cr0 & CR0_PG_MASK))) {
        goto refused;
    }
    if ((old_cr0 & ~cr0 & CR0_PG_MASK) && (env->cr[4] & CR4_PCIDE_MASK)) {
        goto refused;
    }
    if ((cr0 & ~old_cr0 & CR0_PG_MASK) && (env->efer & MSR_EFER_LME)) {
        const bool pae = env->cr[4] & CR4_PAE_MASK;

        if (!(env->efer & MSR_EFER_LMA)) {
            /* This starts long mode. */
            const int tss = (env->tr.flags >> DESC_TYPE_SHIFT) & 15;

            if (!pae || (env->segs[R_CS].flags & DESC_L_MASK) || tss == 1 ||
                tss == 3) {
                goto refused;
            }
        } else if (!pae) {
            /* Unicorn runs 64-bit code without paging, too. A program that
             * takes paging for granted writes PG as it would find it on a
             * processor, but there are no tables: paging stays off. */
            cr0 &= ~CR0_PG_MASK;
        }
    }
    /* The intercept of all writes comes first, then the one of writes that
     * change a flag other than TS and MP. */
    cpu_svm_check_intercept_param(env, SVM_EXIT_WRITE_CR0, 0, retaddr);
    if ((cr0 ^ old_cr0) & ~(SVM_CR0_SELECTIVE_MASK | CR0_ET_MASK)) {
        cpu_svm_check_intercept_param(env, SVM_EXIT_CR0_SEL_WRITE, 0, retaddr);
    }
    if (((cr0 ^ old_cr0) & (CR0_PG_MASK | CR0_CD_MASK | CR0_NW_MASK)) &&
        (cr0 & CR0_PG_MASK) && (env->cr[4] & CR4_PAE_MASK) &&
        !(env->efer & MSR_EFER_LME) && !x86_pdptes_ok(env, env->cr[3])) {
        goto refused;
    }
    cpu_x86_update_cr0(env, cr0);
    return;
refused:
    raise_exception_err_ra(env, EXCP0D_GPF, 0, retaddr);
}

static void x86_write_cr3(CPUX86State *env, target_ulong value,
                          uintptr_t retaddr)
{
#ifdef TARGET_X86_64
    if (env->cr[4] & CR4_PCIDE_MASK) {
        /* It says whether the entries of the new PCID stay in the TLB. */
        value &= ~(1ULL << 63);
    }
#endif
    if ((env->cr[0] & CR0_PG_MASK) && (env->efer & MSR_EFER_LMA) &&
        (value & ~MAKE_64BIT_MASK(0, env_archcpu(env)->phys_bits))) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, retaddr);
    }
    cpu_svm_check_intercept_param(env, SVM_EXIT_WRITE_CR3, 0, retaddr);
    if ((env->cr[0] & CR0_PG_MASK) && !(env->efer & MSR_EFER_LMA) &&
        (env->cr[4] & CR4_PAE_MASK) && !x86_pdptes_ok(env, value)) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, retaddr);
    }
    cpu_x86_update_cr3(env, value);
}

/* The flags of CR4 that this processor has: CPUID tells of each, but for
 * PCE. */
static uint32_t x86_cr4_flags(CPUX86State *env)
{
    static const struct {
        uint32_t flags;
        FeatureWord word;
        uint32_t feature;
    } table[] = {
        {CR4_VME_MASK | CR4_PVI_MASK, FEAT_1_EDX, CPUID_VME},
        {CR4_TSD_MASK, FEAT_1_EDX, CPUID_TSC},
        {CR4_DE_MASK, FEAT_1_EDX, CPUID_DE},
        {CR4_PSE_MASK, FEAT_1_EDX, CPUID_PSE},
        {CR4_PAE_MASK, FEAT_1_EDX, CPUID_PAE},
        {CR4_MCE_MASK, FEAT_1_EDX, CPUID_MCE},
        {CR4_PGE_MASK, FEAT_1_EDX, CPUID_PGE},
        {CR4_OSFXSR_MASK, FEAT_1_EDX, CPUID_FXSR},
        {CR4_OSXMMEXCPT_MASK, FEAT_1_EDX, CPUID_SSE},
        {CR4_UMIP_MASK, FEAT_7_0_ECX, CPUID_7_0_ECX_UMIP},
        {CR4_LA57_MASK, FEAT_7_0_ECX, CPUID_7_0_ECX_LA57},
        {CR4_FSGSBASE_MASK, FEAT_7_0_EBX, CPUID_7_0_EBX_FSGSBASE},
        {CR4_PCIDE_MASK, FEAT_1_ECX, CPUID_EXT_PCID},
        {CR4_OSXSAVE_MASK, FEAT_1_ECX, CPUID_EXT_XSAVE},
        {CR4_SMEP_MASK, FEAT_7_0_EBX, CPUID_7_0_EBX_SMEP},
        {CR4_SMAP_MASK, FEAT_7_0_EBX, CPUID_7_0_EBX_SMAP},
        {CR4_PKE_MASK, FEAT_7_0_ECX, CPUID_7_0_ECX_PKU},
    };
    uint32_t flags = CR4_PCE_MASK;
    size_t i;

    for (i = 0; i < ARRAY_SIZE(table); i++) {
        if (env->features[table[i].word] & table[i].feature) {
            flags |= table[i].flags;
        }
    }
    return flags;
}

static void x86_write_cr4(CPUX86State *env, target_ulong value,
                          uintptr_t retaddr)
{
    const target_ulong old_cr4 = env->cr[4];
    const target_ulong changed = value ^ old_cr4;
    const bool paging = env->cr[0] & CR0_PG_MASK;
    const bool long_mode = env->efer & MSR_EFER_LMA;

    /* A flag that the processor does not have. (One that the register API
     * has set may stay.) */
    if (changed & value & ~(target_ulong)x86_cr4_flags(env)) {
        goto refused;
    }
    if (paging && long_mode && (changed & (CR4_PAE_MASK | CR4_LA57_MASK))) {
        goto refused;
    }
    if ((changed & value & CR4_PCIDE_MASK) &&
        (!long_mode || (env->cr[3] & 0xfff))) {
        goto refused;
    }
    cpu_svm_check_intercept_param(env, SVM_EXIT_WRITE_CR4, 0, retaddr);
    if (paging && !long_mode && (value & CR4_PAE_MASK) &&
        (changed &
         (CR4_PAE_MASK | CR4_PGE_MASK | CR4_PSE_MASK | CR4_SMEP_MASK)) &&
        !x86_pdptes_ok(env, env->cr[3])) {
        goto refused;
    }
    cpu_x86_update_cr4(env, value);
    return;
refused:
    raise_exception_err_ra(env, EXCP0D_GPF, 0, retaddr);
}

/* An intercept of a virtual machine comes behind the faults that the value
 * raises, but in front of those of the entries that PAE paging reads. */
void helper_write_crN(CPUX86State *env, int reg, target_ulong t0)
{
    switch (reg) {
    case 0:
        x86_write_cr0(env, t0, GETPC());
        break;
    case 3:
        x86_write_cr3(env, t0, GETPC());
        break;
    case 4:
        x86_write_cr4(env, t0, GETPC());
        break;
    case 8:
#if 0
        if (!(env->hflags2 & HF2_VINTR_MASK)) {
            cpu_set_apic_tpr(env_archcpu(env)->apic_state, t0);
        }
#endif
        /* Only the four priority bits exist. */
        if (t0 & ~(target_ulong)0x0f) {
            raise_exception_err_ra(env, EXCP0D_GPF, 0, GETPC());
        }
        cpu_svm_check_intercept_param(env, SVM_EXIT_WRITE_CR8, 0, GETPC());
        env->v_tpr = env->v_intr_tpr = t0 & 0x0f;
        break;
    default:
        cpu_svm_check_intercept_param(env, SVM_EXIT_WRITE_CR0 + reg, 0,
                                      GETPC());
        env->cr[reg] = t0;
        break;
    }
}

void helper_lmsw(CPUX86State *env, target_ulong t0)
{
    /* only 4 lower bits of CR0 are modified. PE cannot be set to zero
       if already set to one. */
    cpu_x86_update_cr0(env, (env->cr[0] & ~0xe) | (t0 & 0xf));
}

/* Before SGDT, SIDT, SLDT, SMSW and STR above level 0, on a processor that
 * can keep them from programs. The state that names a block has no room for
 * CR4.UMIP. */
void helper_umip(CPUX86State *env)
{
    if (env->cr[4] & CR4_UMIP_MASK) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, GETPC());
    }
}

void helper_invlpg(CPUX86State *env, target_ulong addr)
{
    X86CPU *cpu = env_archcpu(env);

    cpu_svm_check_intercept_param(env, SVM_EXIT_INVLPG, 0, GETPC());
    tlb_flush_page(CPU(cpu), addr);
}

void helper_rdtsc(CPUX86State *env)
{
    uint64_t val;

    if ((env->cr[4] & CR4_TSD_MASK) && ((env->hflags & HF_CPL_MASK) != 0)) {
        raise_exception_ra(env, EXCP0D_GPF, GETPC());
    }
    cpu_svm_check_intercept_param(env, SVM_EXIT_RDTSC, 0, GETPC());

    if (!x86_insn_hooked(env, UC_X86_INS_RDTSC, GETPC())) {
        val = cpu_get_tsc(env) + env->tsc_offset;
        env->regs[R_EAX] = (uint32_t)(val);
        env->regs[R_EDX] = (uint32_t)(val >> 32);
    }
}

void helper_rdtscp(CPUX86State *env)
{
    uint64_t val;

    if ((env->cr[4] & CR4_TSD_MASK) && ((env->hflags & HF_CPL_MASK) != 0)) {
        raise_exception_ra(env, EXCP0D_GPF, GETPC());
    }
    cpu_svm_check_intercept_param(env, SVM_EXIT_RDTSC, 0, GETPC());

    if (!x86_insn_hooked(env, UC_X86_INS_RDTSCP, GETPC())) {
        val = cpu_get_tsc(env) + env->tsc_offset;
        env->regs[R_EAX] = (uint32_t)(val);
        env->regs[R_EDX] = (uint32_t)(val >> 32);
        env->regs[R_ECX] = (uint32_t)(env->tsc_aux);
    }
}

void helper_rdpmc(CPUX86State *env)
{
    if (!(env->cr[4] & CR4_PCE_MASK) &&
        ((env->hflags & HF_CPL_MASK) != 0)) {
        raise_exception_ra(env, EXCP0D_GPF, GETPC());
    }
    cpu_svm_check_intercept_param(env, SVM_EXIT_RDPMC, 0, GETPC());

    /* CPUID.0AH advertises no architectural PMU, so every selector is
     * unsupported.  Fail closed instead of fabricating a counter value. */
    raise_exception_ra(env, EXCP0D_GPF, GETPC());
}

/* RDMSR and WRMSR name the MSR in ECX and move its value through EDX:EAX,
 * which a UC_HOOK_INSN callback can read and replace. A callback that
 * returns nonzero completes the instruction itself. The APX forms with an
 * immediate index leave no register naming the MSR, so they run no hooks. */
/* The callers check the SVM intercept first. False for a write that
 * faults, which changes nothing. */
static bool x86_msr_write_ok(CPUX86State *env, uint32_t index, uint64_t val)
{
    switch (index) {
    case MSR_IA32_SYSENTER_CS:
        env->sysenter_cs = val;
        break;
    case MSR_IA32_SYSENTER_ESP:
        env->sysenter_esp = val;
        break;
    case MSR_IA32_SYSENTER_EIP:
        env->sysenter_eip = val;
        break;
    case MSR_IA32_APICBASE:
        // cpu_set_apic_base(env_archcpu(env)->apic_state, val);
        break;
    case MSR_EFER:
        {
            uint64_t update_mask;

            update_mask = 0;
            if (env->features[FEAT_8000_0001_EDX] & CPUID_EXT2_SYSCALL) {
                update_mask |= MSR_EFER_SCE;
            }
            if (env->features[FEAT_8000_0001_EDX] & CPUID_EXT2_LM) {
                update_mask |= MSR_EFER_LME;
            }
            if (env->features[FEAT_8000_0001_EDX] & CPUID_EXT2_FFXSR) {
                update_mask |= MSR_EFER_FFXSR;
            }
            if (env->features[FEAT_8000_0001_EDX] & CPUID_EXT2_NX) {
                update_mask |= MSR_EFER_NXE;
            }
            if (env->features[FEAT_8000_0001_ECX] & CPUID_EXT3_SVM) {
                update_mask |= MSR_EFER_SVME;
            }
            if (env->features[FEAT_8000_0001_EDX] & CPUID_EXT2_FFXSR) {
                update_mask |= MSR_EFER_FFXSR;
            }
            cpu_load_efer(env, (env->efer & ~update_mask) |
                          (val & update_mask));
        }
        break;
    case MSR_STAR:
        env->star = val;
        break;
    case MSR_PAT:
        env->pat = val;
        break;
    case MSR_VM_HSAVE_PA:
        env->vm_hsave = val;
        break;
#ifdef TARGET_X86_64
    case MSR_LSTAR:
        env->lstar = val;
        break;
    case MSR_CSTAR:
        env->cstar = val;
        break;
    case MSR_FMASK:
        env->fmask = val;
        break;
    /* A base outside the canonical form is refused. */
    case MSR_FSBASE:
        if (!x86_cpu_canonical_value(env, val)) {
            return false;
        }
        env->segs[R_FS].base = val;
        break;
    case MSR_GSBASE:
        if (!x86_cpu_canonical_value(env, val)) {
            return false;
        }
        env->segs[R_GS].base = val;
        break;
    case MSR_KERNELGSBASE:
        if (!x86_cpu_canonical_value(env, val)) {
            return false;
        }
        env->kernelgsbase = val;
        break;
#endif
    case MSR_MTRRphysBase(0):
    case MSR_MTRRphysBase(1):
    case MSR_MTRRphysBase(2):
    case MSR_MTRRphysBase(3):
    case MSR_MTRRphysBase(4):
    case MSR_MTRRphysBase(5):
    case MSR_MTRRphysBase(6):
    case MSR_MTRRphysBase(7):
        env->mtrr_var[(index - MSR_MTRRphysBase(0)) / 2].base = val;
        break;
    case MSR_MTRRphysMask(0):
    case MSR_MTRRphysMask(1):
    case MSR_MTRRphysMask(2):
    case MSR_MTRRphysMask(3):
    case MSR_MTRRphysMask(4):
    case MSR_MTRRphysMask(5):
    case MSR_MTRRphysMask(6):
    case MSR_MTRRphysMask(7):
        env->mtrr_var[(index - MSR_MTRRphysMask(0)) / 2].mask = val;
        break;
    case MSR_MTRRfix64K_00000:
        env->mtrr_fixed[index - MSR_MTRRfix64K_00000] = val;
        break;
    case MSR_MTRRfix16K_80000:
    case MSR_MTRRfix16K_A0000:
        env->mtrr_fixed[index - MSR_MTRRfix16K_80000 + 1] = val;
        break;
    case MSR_MTRRfix4K_C0000:
    case MSR_MTRRfix4K_C8000:
    case MSR_MTRRfix4K_D0000:
    case MSR_MTRRfix4K_D8000:
    case MSR_MTRRfix4K_E0000:
    case MSR_MTRRfix4K_E8000:
    case MSR_MTRRfix4K_F0000:
    case MSR_MTRRfix4K_F8000:
        env->mtrr_fixed[index - MSR_MTRRfix4K_C0000 + 3] = val;
        break;
    case MSR_MTRRdefType:
        env->mtrr_deftype = val;
        break;
    case MSR_MCG_STATUS:
        env->mcg_status = val;
        break;
    case MSR_MCG_CTL:
        if ((env->mcg_cap & MCG_CTL_P)
            && (val == 0 || val == ~(uint64_t)0)) {
            env->mcg_ctl = val;
        }
        break;
    case MSR_TSC_AUX:
        env->tsc_aux = (uint32_t)val;
        break;
    case MSR_IA32_MISC_ENABLE:
        env->msr_ia32_misc_enable = val;
        break;
    case MSR_IA32_PASID:
        if (!(env->features[FEAT_7_0_ECX] & CPUID_7_0_ECX_ENQCMD) ||
            (val & ~UINT64_C(0x800fffff))) {
            return false;
        }
        env->msr_ia32_pasid = val;
        break;
    case MSR_IA32_BNDCFGS:
        /* FIXME: #GP if reserved bits are set.  */
        /* FIXME: Extend highest implemented bit of linear address.  */
        env->msr_bndcfgs = val;
        cpu_sync_bndcs_hflags(env);
        break;
    default:
        if (index >= MSR_MC0_CTL
            && index < MSR_MC0_CTL +
            (4 * env->mcg_cap & 0xff)) {
            uint32_t offset = index - MSR_MC0_CTL;
            if ((offset & 0x3) != 0
                || (val == 0 || val == ~(uint64_t)0)) {
                env->mce_banks[offset] = val;
            }
            break;
        }
        return false;
    }
    return true;
}

/* The flags of EFER that this processor has. */
static uint64_t x86_efer_flags(CPUX86State *env)
{
    const uint32_t edx = env->features[FEAT_8000_0001_EDX];
    uint64_t flags = 0;

    if (edx & CPUID_EXT2_SYSCALL) {
        flags |= MSR_EFER_SCE;
    }
    if (edx & CPUID_EXT2_LM) {
        flags |= MSR_EFER_LME | MSR_EFER_LMA;
    }
    if (edx & CPUID_EXT2_NX) {
        flags |= MSR_EFER_NXE;
    }
    if (edx & CPUID_EXT2_FFXSR) {
        flags |= MSR_EFER_FFXSR;
    }
    if (env->features[FEAT_8000_0001_ECX] & CPUID_EXT3_SVM) {
        flags |= MSR_EFER_SVME;
    }
    return flags;
}

/* Whether a program may write a value to an MSR: the processor refuses
 * reserved bits, memory types that do not exist and addresses outside the
 * canonical form. The register API may write any value to these. */
static bool x86_msr_value_ok(CPUX86State *env, uint32_t index, uint64_t val)
{
    int i;

    switch (index) {
    case MSR_EFER:
        if (val & ~x86_efer_flags(env)) {
            return false;
        }
        /* LMA only reports. An Intel processor ignores what is written to
         * it, and an AMD processor takes nothing but its value. */
        if (((val ^ env->efer) & MSR_EFER_LMA) && !IS_INTEL_CPU(env)) {
            return false;
        }
        /* Paging does not go on in another mode. */
        return !((val ^ env->efer) & MSR_EFER_LME) ||
               !((env->cr[0] & CR0_PG_MASK) || (env->efer & MSR_EFER_LMA));
    case MSR_PAT:
        for (i = 0; i < 64; i += 8) {
            const uint8_t type = val >> i;

            if (type > 7 || type == 2 || type == 3) {
                return false;
            }
        }
        return true;
    case MSR_TSC_AUX:
        /* 32 bits; an AMD processor ignores the others. */
        return !IS_INTEL_CPU(env) || val <= UINT32_MAX;
    case MSR_IA32_SYSENTER_ESP:
    case MSR_IA32_SYSENTER_EIP:
#ifdef TARGET_X86_64
    case MSR_LSTAR:
    case MSR_CSTAR:
#endif
        return x86_cpu_canonical_value(env, val);
    case MSR_VM_HSAVE_PA:
        return x86_physical_page(env, val);
    default:
        return true;
    }
}

static void x86_msr_write(CPUX86State *env, uint32_t index, uint64_t val,
                          uintptr_t retaddr)
{
    if (!x86_msr_value_ok(env, index, val) ||
        !x86_msr_write_ok(env, index, val)) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, retaddr);
    }
}

void helper_wrmsr(CPUX86State *env)
{
    uint64_t val;

    cpu_svm_check_intercept_param(env, SVM_EXIT_MSR, 1, GETPC());
    if (x86_insn_hooked(env, UC_X86_INS_WRMSR, GETPC())) {
        return;
    }
    val = ((uint32_t)env->regs[R_EAX]) |
          ((uint64_t)(uint32_t)env->regs[R_EDX] << 32);
    x86_msr_write(env, (uint32_t)env->regs[R_ECX], val, GETPC());
}

/* The callers check the SVM intercept first. False for a read that
 * faults. */
static bool x86_msr_read_ok(CPUX86State *env, uint32_t index, uint64_t *out)
{
    X86CPU *x86_cpu = env_archcpu(env);
    uint64_t val;

    switch (index) {
    case MSR_IA32_SYSENTER_CS:
        val = env->sysenter_cs;
        break;
    case MSR_IA32_SYSENTER_ESP:
        val = env->sysenter_esp;
        break;
    case MSR_IA32_SYSENTER_EIP:
        val = env->sysenter_eip;
        break;
    case MSR_IA32_APICBASE:
        val = 0; // cpu_get_apic_base(env_archcpu(env)->apic_state);
        break;
    case MSR_EFER:
        val = env->efer;
        break;
    case MSR_STAR:
        val = env->star;
        break;
    case MSR_PAT:
        val = env->pat;
        break;
    case MSR_VM_HSAVE_PA:
        val = env->vm_hsave;
        break;
    case MSR_IA32_PERF_STATUS:
        /* tsc_increment_by_tick */
        val = 1000ULL;
        /* CPU multiplier */
        val |= (((uint64_t)4ULL) << 40);
        break;
#ifdef TARGET_X86_64
    case MSR_LSTAR:
        val = env->lstar;
        break;
    case MSR_CSTAR:
        val = env->cstar;
        break;
    case MSR_FMASK:
        val = env->fmask;
        break;
    case MSR_FSBASE:
        val = env->segs[R_FS].base;
        break;
    case MSR_GSBASE:
        val = env->segs[R_GS].base;
        break;
    case MSR_KERNELGSBASE:
        val = env->kernelgsbase;
        break;
    case MSR_TSC_AUX:
        val = env->tsc_aux;
        break;
#endif
    case MSR_SMI_COUNT:
        val = env->msr_smi_count;
        break;
    case MSR_MTRRphysBase(0):
    case MSR_MTRRphysBase(1):
    case MSR_MTRRphysBase(2):
    case MSR_MTRRphysBase(3):
    case MSR_MTRRphysBase(4):
    case MSR_MTRRphysBase(5):
    case MSR_MTRRphysBase(6):
    case MSR_MTRRphysBase(7):
        val = env->mtrr_var[(index - MSR_MTRRphysBase(0)) / 2].base;
        break;
    case MSR_MTRRphysMask(0):
    case MSR_MTRRphysMask(1):
    case MSR_MTRRphysMask(2):
    case MSR_MTRRphysMask(3):
    case MSR_MTRRphysMask(4):
    case MSR_MTRRphysMask(5):
    case MSR_MTRRphysMask(6):
    case MSR_MTRRphysMask(7):
        val = env->mtrr_var[(index - MSR_MTRRphysMask(0)) / 2].mask;
        break;
    case MSR_MTRRfix64K_00000:
        val = env->mtrr_fixed[0];
        break;
    case MSR_MTRRfix16K_80000:
    case MSR_MTRRfix16K_A0000:
        val = env->mtrr_fixed[index - MSR_MTRRfix16K_80000 + 1];
        break;
    case MSR_MTRRfix4K_C0000:
    case MSR_MTRRfix4K_C8000:
    case MSR_MTRRfix4K_D0000:
    case MSR_MTRRfix4K_D8000:
    case MSR_MTRRfix4K_E0000:
    case MSR_MTRRfix4K_E8000:
    case MSR_MTRRfix4K_F0000:
    case MSR_MTRRfix4K_F8000:
        val = env->mtrr_fixed[index - MSR_MTRRfix4K_C0000 + 3];
        break;
    case MSR_MTRRdefType:
        val = env->mtrr_deftype;
        break;
    case MSR_MTRRcap:
        if (env->features[FEAT_1_EDX] & CPUID_MTRR) {
            val = MSR_MTRRcap_VCNT | MSR_MTRRcap_FIXRANGE_SUPPORT |
                MSR_MTRRcap_WC_SUPPORTED;
        } else {
            /* XXX: exception? */
            val = 0;
        }
        break;
    case MSR_MCG_CAP:
        val = env->mcg_cap;
        break;
    case MSR_MCG_CTL:
        if (env->mcg_cap & MCG_CTL_P) {
            val = env->mcg_ctl;
        } else {
            val = 0;
        }
        break;
    case MSR_MCG_STATUS:
        val = env->mcg_status;
        break;
    case MSR_IA32_MISC_ENABLE:
        val = env->msr_ia32_misc_enable;
        break;
    case MSR_IA32_PASID:
        if (!(env->features[FEAT_7_0_ECX] & CPUID_7_0_ECX_ENQCMD)) {
            return false;
        }
        val = env->msr_ia32_pasid;
        break;
    case MSR_IA32_BNDCFGS:
        val = env->msr_bndcfgs;
        break;
     case MSR_IA32_UCODE_REV:
        val = x86_cpu->ucode_rev;
        break;
    default:
        if (index >= MSR_MC0_CTL
            && index < MSR_MC0_CTL +
            (4 * env->mcg_cap & 0xff)) {
            uint32_t offset = index - MSR_MC0_CTL;
            val = env->mce_banks[offset];
            break;
        }
        return false;
    }
    *out = val;
    return true;
}

static uint64_t x86_msr_read(CPUX86State *env, uint32_t index,
                             uintptr_t retaddr)
{
    uint64_t val;

    if (!x86_msr_read_ok(env, index, &val)) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, retaddr);
    }
    return val;
}

/* The register API runs outside an instruction, where nothing can be raised
 * and no instruction hook runs: an MSR that RDMSR or WRMSR faults on is an
 * error there. */
bool x86_api_msr_read(CPUX86State *env, uint32_t index, uint64_t *val)
{
    return x86_msr_read_ok(env, index, val);
}

bool x86_api_msr_write(CPUX86State *env, uint32_t index, uint64_t val)
{
    return x86_msr_write_ok(env, index, val);
}

void helper_rdmsr(CPUX86State *env)
{
    uint64_t val;

    cpu_svm_check_intercept_param(env, SVM_EXIT_MSR, 0, GETPC());
    if (x86_insn_hooked(env, UC_X86_INS_RDMSR, GETPC())) {
        return;
    }
    val = x86_msr_read(env, (uint32_t)env->regs[R_ECX], GETPC());
    env->regs[R_EAX] = (uint32_t)(val);
    env->regs[R_EDX] = (uint32_t)(val >> 32);
}

#ifdef TARGET_X86_64
uint64_t helper_apx_rdmsr_imm(CPUX86State *env, uint32_t index)
{
    cpu_svm_check_intercept_param(env, SVM_EXIT_MSR, 0, GETPC());
    return x86_msr_read(env, index, GETPC());
}

void helper_apx_wrmsr_imm(CPUX86State *env, uint32_t index, uint64_t value)
{
    cpu_svm_check_intercept_param(env, SVM_EXIT_MSR, 1, GETPC());
    x86_msr_write(env, index, value, GETPC());
}
#endif

static void do_hlt(X86CPU *cpu)
{
    CPUState *cs = CPU(cpu);
    CPUX86State *env = &cpu->env;

    cpu_x86_end_instruction(env);
    cs->halted = 1;
    cs->exception_index = EXCP_HLT;
    cpu_loop_exit(cs);
}

void helper_hlt(CPUX86State *env, int next_eip_addend)
{
    X86CPU *cpu = env_archcpu(env);

    cpu_svm_check_intercept_param(env, SVM_EXIT_HLT, 0, GETPC());
    env->eip += next_eip_addend;

    do_hlt(cpu);
}

void helper_monitor(CPUX86State *env, target_ulong ptr)
{
    if ((uint32_t)env->regs[R_ECX] != 0) {
        raise_exception_ra(env, EXCP0D_GPF, GETPC());
    }
    /* XXX: store address? */
    cpu_svm_check_intercept_param(env, SVM_EXIT_MONITOR, 0, GETPC());
}

void helper_mwait(CPUX86State *env, int next_eip_addend)
{
    CPUState *cs = env_cpu(env);
    X86CPU *cpu = env_archcpu(env);

    if ((uint32_t)env->regs[R_ECX] != 0) {
        raise_exception_ra(env, EXCP0D_GPF, GETPC());
    }

    cpu_svm_check_intercept_param(env, SVM_EXIT_MWAIT, 0, GETPC());
    env->eip += next_eip_addend;

    /* XXX: not complete but not completely erroneous */
    // if (cs->cpu_index != 0 || CPU_NEXT(cs) != NULL) { // TODO
    if (cs->cpu_index != 0) {
        // do_pause(cpu);
    } else {
        do_hlt(cpu);
    }
}

void helper_debug(CPUX86State *env)
{
    CPUState *cs = env_cpu(env);

    cs->exception_index = EXCP_DEBUG;
    cpu_loop_exit(cs);
}

#ifdef TARGET_X86_64
void helper_apx_jmpabs(CPUX86State *env, uint64_t target)
{
    const int shift = (env->cr[4] & CR4_LA57_MASK) ? 56 : 47;
    const int64_t sign_extension = (int64_t)target >> shift;

    if (sign_extension != 0 && sign_extension != -1) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, GETPC());
    }
    env->eip = target;
}

static uint64_t apx_scalar_width_mask(int width)
{
    return width == 8 ? UINT64_MAX : (UINT64_C(1) << (width * 8)) - 1;
}

static uint64_t apx_scalar_read_gpr(CPUX86State *env, int reg, int width)
{
    const uint64_t value = reg < 16 ? env->regs[reg]
                                    : env->apx_regs[reg - 16];

    return value & apx_scalar_width_mask(width);
}

static void apx_scalar_write_gpr(CPUX86State *env, int reg, int width,
                                 uint64_t value)
{
    uint64_t *slot = reg < 16 ? &env->regs[reg]
                              : &env->apx_regs[reg - 16];

    value &= apx_scalar_width_mask(width);
    if (width < 4) {
        const uint64_t mask = apx_scalar_width_mask(width);

        *slot = (*slot & ~mask) | value;
    } else {
        *slot = value;
    }
    if (reg >= 16) {
        env->xstate_bv |= XSTATE_APX_MASK;
    }
}

static int64_t apx_scalar_signed(uint64_t value, int width)
{
    switch (width) {
    case 1:
        return (int8_t)value;
    case 2:
        return (int16_t)value;
    case 4:
        return (int32_t)value;
    default:
        return (int64_t)value;
    }
}

static void apx_scalar_set_flag(uint32_t *flags, uint32_t mask, bool value)
{
    if (value) {
        *flags |= mask;
    } else {
        *flags &= ~mask;
    }
}

static uint32_t apx_scalar_szp_flags(uint32_t flags, uint64_t result,
                                     int width)
{
    const uint64_t mask = apx_scalar_width_mask(width);
    const uint64_t sign = UINT64_C(1) << (width * 8 - 1);

    result &= mask;
    flags &= ~(CC_S | CC_Z | CC_P);
    if (result & sign) {
        flags |= CC_S;
    }
    if (result == 0) {
        flags |= CC_Z;
    }
    flags |= parity_table[result & 0xff];
    return flags;
}

static uint64_t apx_scalar_pdep(uint64_t source, uint64_t mask, int width)
{
    uint64_t result = 0;
    unsigned int source_bit = 0;

    mask &= apx_scalar_width_mask(width);
    for (unsigned int bit = 0; bit < (unsigned int)width * 8; ++bit) {
        if ((mask >> bit) & 1) {
            result |= ((source >> source_bit) & 1) << bit;
            ++source_bit;
        }
    }
    return result;
}

static uint64_t apx_scalar_pext(uint64_t source, uint64_t mask, int width)
{
    uint64_t result = 0;
    unsigned int destination_bit = 0;

    mask &= apx_scalar_width_mask(width);
    for (unsigned int bit = 0; bit < (unsigned int)width * 8; ++bit) {
        if ((mask >> bit) & 1) {
            result |= ((source >> bit) & 1) << destination_bit;
            ++destination_bit;
        }
    }
    return result;
}

void helper_apx_scalar_reg(CPUX86State *env, uint32_t desc,
                           uint64_t immediate)
{
    const int dst = (desc >> APX_SCALAR_DST_SHIFT) & APX_SCALAR_REG_MASK;
    const int src1 = (desc >> APX_SCALAR_SRC1_SHIFT) & APX_SCALAR_REG_MASK;
    const int src2 = (desc >> APX_SCALAR_SRC2_SHIFT) & APX_SCALAR_REG_MASK;
    const int width = 1 << ((desc >> APX_SCALAR_WIDTH_SHIFT) & 3);
    const unsigned int bits = width * 8;
    const uint64_t width_mask = apx_scalar_width_mask(width);
    const uint64_t sign_mask = UINT64_C(1) << (bits - 1);
    const APXScalarOp operation =
        (desc >> APX_SCALAR_OP_SHIFT) & APX_SCALAR_OP_MASK;
    const bool no_flags = (desc & APX_SCALAR_NO_FLAGS) != 0;
    const uint64_t left = apx_scalar_read_gpr(env, src1, width);
    const uint64_t right = apx_scalar_read_gpr(env, src2, width);
    uint32_t flags = cpu_compute_eflags(env);
    uint64_t result = left;
    bool write_flags = false;

    switch (operation) {
    case APX_SCALAR_INC:
    case APX_SCALAR_DEC: {
        const bool decrement = operation == APX_SCALAR_DEC;

        result = (left + (decrement ? width_mask : 1)) & width_mask;
        if (!no_flags) {
            flags = apx_scalar_szp_flags(flags, result, width);
            apx_scalar_set_flag(&flags, CC_A,
                                ((left ^ UINT64_C(1) ^ result) & 0x10) != 0);
            apx_scalar_set_flag(&flags, CC_O,
                                decrement ? left == sign_mask
                                          : left == sign_mask - 1);
            write_flags = true;
        }
        break;
    }
    case APX_SCALAR_NOT:
        result = ~left & width_mask;
        break;
    case APX_SCALAR_NEG:
        result = (UINT64_C(0) - left) & width_mask;
        if (!no_flags) {
            flags = apx_scalar_szp_flags(flags, result, width);
            apx_scalar_set_flag(&flags, CC_C, left != 0);
            apx_scalar_set_flag(&flags, CC_A,
                                ((left ^ result) & 0x10) != 0);
            apx_scalar_set_flag(&flags, CC_O, left == sign_mask);
            write_flags = true;
        }
        break;
    case APX_SCALAR_ROL:
    case APX_SCALAR_ROR: {
        unsigned int count = (desc & APX_SCALAR_COUNT_CL)
                                 ? env->regs[R_ECX] & 0xff
                                 : (unsigned int)immediate;

        count &= width == 8 ? 63 : 31;
        count %= bits;
        if (count != 0) {
            if (operation == APX_SCALAR_ROL) {
                result = ((left << count) | (left >> (bits - count))) &
                         width_mask;
                if (!no_flags) {
                    const bool carry = result & 1;

                    apx_scalar_set_flag(&flags, CC_C, carry);
                    if (count == 1) {
                        apx_scalar_set_flag(&flags, CC_O,
                                            ((result & sign_mask) != 0) ^
                                                carry);
                    }
                }
            } else {
                result = (left >> count) |
                         ((left << (bits - count)) & width_mask);
                if (!no_flags) {
                    apx_scalar_set_flag(&flags, CC_C,
                                        (result & sign_mask) != 0);
                    if (count == 1) {
                        apx_scalar_set_flag(
                            &flags, CC_O,
                            ((result >> (bits - 1)) ^
                             (result >> (bits - 2))) & 1);
                    }
                }
            }
            write_flags = !no_flags;
        }
        break;
    }
    case APX_SCALAR_RCL:
    case APX_SCALAR_RCR: {
        unsigned int count = (desc & APX_SCALAR_COUNT_CL)
                                 ? env->regs[R_ECX] & 0xff
                                 : (unsigned int)immediate;
        const unsigned int extended_bits = bits + 1;
        const uint64_t old_carry = (flags & CC_C) != 0;
        bool carry;

        count &= width == 8 ? 63 : 31;
        if (width < 4) {
            count %= extended_bits;
        }
        if (count != 0) {
            if (operation == APX_SCALAR_RCL) {
                result = ((left << count) & width_mask) |
                         (old_carry << (count - 1));
                if (count != 1) {
                    result |= left >> (extended_bits - count);
                }
                carry = (left >> (bits - count)) & 1;
            } else {
                result = (left >> count) |
                         (old_carry << (bits - count));
                if (count != 1) {
                    result |= (left << (extended_bits - count)) & width_mask;
                }
                carry = (left >> (count - 1)) & 1;
            }
            if (!no_flags) {
                apx_scalar_set_flag(&flags, CC_C, carry);
                if (count == 1) {
                    if (operation == APX_SCALAR_RCL) {
                        apx_scalar_set_flag(&flags, CC_O,
                                            ((result & sign_mask) != 0) ^
                                                carry);
                    } else {
                        apx_scalar_set_flag(
                            &flags, CC_O,
                            ((result >> (bits - 1)) ^
                             (result >> (bits - 2))) & 1);
                    }
                }
                write_flags = true;
            }
        }
        break;
    }
    case APX_SCALAR_SHL:
    case APX_SCALAR_SHR:
    case APX_SCALAR_SAR: {
        unsigned int count = (desc & APX_SCALAR_COUNT_CL)
                                 ? env->regs[R_ECX] & 0xff
                                 : (unsigned int)immediate;

        count &= width == 8 ? 63 : 31;
        if (count != 0) {
            bool carry = (flags & CC_C) != 0;

            if (operation == APX_SCALAR_SHL) {
                if (count <= bits) {
                    carry = (left >> (bits - count)) & 1;
                }
                result = count >= bits ? 0 : (left << count) & width_mask;
                if (!no_flags && count == 1) {
                    apx_scalar_set_flag(&flags, CC_O,
                                        ((result & sign_mask) != 0) ^ carry);
                }
            } else if (operation == APX_SCALAR_SHR) {
                if (count <= bits) {
                    carry = (left >> (count - 1)) & 1;
                }
                result = count >= bits ? 0 : left >> count;
                if (!no_flags && count == 1) {
                    apx_scalar_set_flag(&flags, CC_O,
                                        (left & sign_mask) != 0);
                }
            } else {
                if (count <= bits) {
                    carry = (left >> (count - 1)) & 1;
                }
                result = count >= bits
                             ? (left & sign_mask ? width_mask : 0)
                             : (uint64_t)(apx_scalar_signed(left, width) >>
                                          count) &
                                   width_mask;
                if (!no_flags && count == 1) {
                    apx_scalar_set_flag(&flags, CC_O, false);
                }
            }
            if (!no_flags) {
                if (count <= bits) {
                    apx_scalar_set_flag(&flags, CC_C, carry);
                }
                flags = apx_scalar_szp_flags(flags, result, width);
                write_flags = true;
            }
        }
        break;
    }
    case APX_SCALAR_SHLD:
    case APX_SCALAR_SHRD: {
        unsigned int count = (desc & APX_SCALAR_COUNT_CL)
                                 ? env->regs[R_ECX] & 0xff
                                 : (unsigned int)immediate;

        count &= width == 8 ? 63 : 31;
        if (count != 0 && count <= bits) {
            const bool old_sign = (left & sign_mask) != 0;
            bool carry;

            if (operation == APX_SCALAR_SHLD) {
                carry = (left >> (bits - count)) & 1;
                result = ((left << count) | (right >> (bits - count))) &
                         width_mask;
            } else {
                carry = (left >> (count - 1)) & 1;
                result = (left >> count) |
                         ((right << (bits - count)) & width_mask);
            }
            if (!no_flags) {
                apx_scalar_set_flag(&flags, CC_C, carry);
                flags = apx_scalar_szp_flags(flags, result, width);
                if (count == 1) {
                    apx_scalar_set_flag(
                        &flags, CC_O,
                        operation == APX_SCALAR_SHLD
                            ? ((result & sign_mask) != 0) ^ carry
                            : old_sign ^ ((result & sign_mask) != 0));
                }
                write_flags = true;
            }
        }
        break;
    }
    case APX_SCALAR_IMUL: {
        bool overflow;

        if (width == 8) {
            uint64_t product_low;
            uint64_t product_high;

            muls64(&product_low, &product_high, (int64_t)left,
                   (int64_t)right);
            result = product_low;
            overflow = product_high !=
                       ((result & sign_mask) ? UINT64_MAX : UINT64_C(0));
        } else {
            const int64_t product = apx_scalar_signed(left, width) *
                                    apx_scalar_signed(right, width);

            result = (uint64_t)product & width_mask;
            overflow = product != apx_scalar_signed(result, width);
        }
        if (!no_flags) {
            apx_scalar_set_flag(&flags, CC_C, overflow);
            apx_scalar_set_flag(&flags, CC_O, overflow);
            write_flags = true;
        }
        break;
    }
    case APX_SCALAR_ADCX:
    case APX_SCALAR_ADOX: {
        const uint32_t chain_flag = operation == APX_SCALAR_ADCX ? CC_C : CC_O;
        const uint64_t carry = (flags & chain_flag) != 0;
        const uint64_t partial = left + right;
        const uint64_t sum = partial + carry;
        const bool carry_out = width == 8
                                   ? partial < left || sum < partial
                                   : (sum >> bits) != 0;

        result = sum & width_mask;
        apx_scalar_set_flag(&flags, chain_flag, carry_out);
        write_flags = true;
        break;
    }
    case APX_SCALAR_ANDN:
        result = ~left & right & width_mask;
        if (!no_flags) {
            flags = apx_scalar_szp_flags(flags, result, width);
            apx_scalar_set_flag(&flags, CC_C, false);
            apx_scalar_set_flag(&flags, CC_O, false);
            write_flags = true;
        }
        break;
    case APX_SCALAR_BEXTR: {
        const unsigned int start = left & 0xff;
        const unsigned int length = (left >> 8) & 0xff;

        result = start >= bits ? 0 : right >> start;
        if (length < bits && length < 64) {
            result &= length == 0 ? 0 : (UINT64_C(1) << length) - 1;
        }
        if (!no_flags) {
            apx_scalar_set_flag(&flags, CC_C, false);
            apx_scalar_set_flag(&flags, CC_O, false);
            apx_scalar_set_flag(&flags, CC_Z, result == 0);
            write_flags = true;
        }
        break;
    }
    case APX_SCALAR_BLSR:
        result = right & (right - 1);
        goto bls_flags;
    case APX_SCALAR_BLSMSK:
        result = right ^ (right - 1);
        goto bls_flags;
    case APX_SCALAR_BLSI:
        result = right & (UINT64_C(0) - right);
    bls_flags:
        result &= width_mask;
        if (!no_flags) {
            flags = apx_scalar_szp_flags(flags, result, width);
            if (operation == APX_SCALAR_BLSI) {
                apx_scalar_set_flag(&flags, CC_C, right != 0);
            } else {
                apx_scalar_set_flag(&flags, CC_C, right == 0);
            }
            apx_scalar_set_flag(&flags, CC_O, false);
            write_flags = true;
        }
        break;
    case APX_SCALAR_BZHI: {
        const unsigned int index = left & 0xff;

        result = index >= bits
                     ? right
                     : index == 0 ? 0
                                  : right & ((UINT64_C(1) << index) - 1);
        if (!no_flags) {
            flags = apx_scalar_szp_flags(flags, result, width);
            apx_scalar_set_flag(&flags, CC_C, index >= bits);
            apx_scalar_set_flag(&flags, CC_O, false);
            write_flags = true;
        }
        break;
    }
    case APX_SCALAR_PDEP:
        result = apx_scalar_pdep(left, right, width);
        break;
    case APX_SCALAR_PEXT:
        result = apx_scalar_pext(left, right, width);
        break;
    case APX_SCALAR_SARX: {
        const unsigned int count = left & (bits - 1);

        result = (uint64_t)(apx_scalar_signed(right, width) >> count) &
                 width_mask;
        break;
    }
    case APX_SCALAR_SHLX:
        result = (right << (left & (bits - 1))) & width_mask;
        break;
    case APX_SCALAR_SHRX:
        result = right >> (left & (bits - 1));
        break;
    case APX_SCALAR_RORX: {
        const unsigned int count = immediate & (bits - 1);

        result = count == 0
                     ? right
                     : (right >> count) |
                           ((right << (bits - count)) & width_mask);
        break;
    }
    case APX_SCALAR_LZCNT:
    case APX_SCALAR_TZCNT:
    case APX_SCALAR_POPCNT: {
        if (operation == APX_SCALAR_LZCNT) {
            result = right == 0 ? bits
                                : width == 8 ? clz64(right)
                                             : clz32(right) - (32 - bits);
        } else if (operation == APX_SCALAR_TZCNT) {
            result = right == 0 ? bits
                                : width == 8 ? ctz64(right) : ctz32(right);
        } else {
            result = ctpop64(right);
        }
        if (!no_flags) {
            if (operation == APX_SCALAR_POPCNT) {
                flags &= ~(CC_C | CC_P | CC_A | CC_Z | CC_S | CC_O);
                if (result == 0) {
                    flags |= CC_Z;
                }
            } else {
                apx_scalar_set_flag(&flags, CC_C, right == 0);
                apx_scalar_set_flag(&flags, CC_Z, result == 0);
                apx_scalar_set_flag(&flags, CC_S, false);
                apx_scalar_set_flag(&flags, CC_O, false);
            }
            write_flags = true;
        }
        break;
    }
    case APX_SCALAR_MULX: {
        const uint64_t multiplier = apx_scalar_read_gpr(env, R_EDX, width);

        if (width == 8) {
            uint64_t product_low;
            uint64_t product_high;

            mulu64(&product_low, &product_high, multiplier, right);
            apx_scalar_write_gpr(env, src1, width, product_low);
            result = product_high;
        } else {
            const uint64_t product = multiplier * right;

            apx_scalar_write_gpr(env, src1, width, product);
            result = product >> bits;
        }
        break;
    }
    default:
        g_assert_not_reached();
    }

    apx_scalar_write_gpr(env, dst, width, result);
    if (write_flags) {
        cpu_load_eflags(env, flags, CC_O | CC_S | CC_Z | CC_A | CC_P | CC_C);
    }
}
#endif

uint64_t helper_rdpkru(CPUX86State *env, uint32_t ecx)
{
    if ((env->cr[4] & CR4_PKE_MASK) == 0) {
        raise_exception_err_ra(env, EXCP06_ILLOP, 0, GETPC());
    }
    if (ecx != 0) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, GETPC());
    }

    return env->pkru;
}

void helper_wrpkru(CPUX86State *env, uint32_t ecx, uint64_t val)
{
    CPUState *cs = env_cpu(env);

    if ((env->cr[4] & CR4_PKE_MASK) == 0) {
        raise_exception_err_ra(env, EXCP06_ILLOP, 0, GETPC());
    }
    if (ecx != 0 || (val & 0xFFFFFFFF00000000ull)) {
        raise_exception_err_ra(env, EXCP0D_GPF, 0, GETPC());
    }

    env->pkru = val;
    tlb_flush(cs);
}
