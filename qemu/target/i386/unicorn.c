/* Unicorn Emulator Engine */
/* Modified by NeverD contributors, 2027-01-01: register state transfers. */
/* Modified by NeverD contributors, 2027-01-01: x87 tag words. */
/* Modified by NeverD contributors, 2026-12-31: live x86 registers. */
/* Modified by NeverD contributors, 2026-12-31: mixed-width GPR batches. */
/* Modified by NeverD contributors, 2026-12-31: long-mode GPR batches
 * and PC writes. */
/* Modified by NeverD contributors, 2026-12-31: physical x87 transfers and
 * checked x86 batches. */
/* Modified by NeverD contributors, 2026-12-31: share x86 register
 * transfers between scalar and batch access. */
/* Modified by NeverD contributors, 2026-12-31: MMX register access. */
/* Modified by NeverD contributors, 2026-12-30: vector lane order,
 * zero-extension of 32-bit writes, packed register buffers and GPR batches. */
/* Modified by NeverD contributors, 2026-12-19: register initialization, access and PC reads. */
/* Modified by NeverD contributors, 2026-12-23: the 16-bit PC from the CS base;
   MSR accesses that fault are an invalid argument; flag writes keep only the
   flags a processor has, and FLAGS writes the low half of EFLAGS; register
   writes to a context keep to its state. */
/* Modified by NeverD contributors, 2026-12-24: CR8 is the task priority MOV CR8 keeps. */
/* Modified by NeverD contributors, 2026-12-24: a 32-bit or 64-bit engine starts with flat segments. */
/* Modified by NeverD contributors, 2026-12-24: a segment register write reports a guest fault. */
/* Modified by NeverD contributors, 2026-12-24: a context restore keeps the breakpoints of the debug registers in step. */
/* Modified by NeverD contributors, 2026-12-24: a new 32-bit engine needs no segment base added;
 * a context leaves the AMX tiles out while they are in their initial state. */
/* Modified by NeverD contributors, 2026-12-25: a segment register written
 * behind a stop or a new PC; the exits of a run are published for every
 * target.
 * Modified by NeverD contributors, 2026-12-26: writes of the null selector
 * while the segments an engine begins with are in use.
 * Modified by NeverD contributors, 2026-12-27: release_common frees the TLB.
 * Modified by NeverD contributors, 2026-12-28: the base and the limit of the
 * code segment: EIP of an address and the other way; reserved bits of debug
 * registers in a saved context; CR8 of the register API holds back virtual
 * interrupts, too.
 * Modified by NeverD contributors, 2026-12-29: tiles that a context leaves
 * out; initialize their bytes in a context only when needed. */
/* By Nguyen Anh Quynh <aquynh@gmail.com>, 2015 */
/* Modified for Unicorn Engine by Chen Huitao<chenhuitao@hfmrit.com>, 2020 */

#include "uc_priv.h"
#include "sysemu/cpus.h"
#include "cpu.h"
#include "unicorn_common.h"
#include <unicorn/x86.h> /* needed for uc_x86_mmr */
#include "unicorn.h"

/* FPn and STn expose the same two host-endian fields without trailing
 * structure padding, even in unaligned buffers from packed contexts. */
enum { X86_FP_BYTES = sizeof(uint64_t) + sizeof(uint16_t) };
QEMU_BUILD_BUG_ON(offsetof(floatx80, high) != sizeof(uint64_t));
#define FPST_INDEX(n) ((env->fpstt + (n)) & 7)
#define FPST(n) (env->fpregs[FPST_INDEX(n)].d)

#define X86_NON_CS_FLAGS (DESC_P_MASK | DESC_S_MASK | DESC_W_MASK | DESC_A_MASK)
static void load_seg_16_helper(CPUX86State *env, int seg, uint32_t selector)
{
    cpu_x86_load_seg_cache(env, seg, selector, (selector << 4), 0xffff,
                           X86_NON_CS_FLAGS);
}

/* The flags a processor can hold; the others read as 0, but bit 1 as 1, which
 * cpu_load_eflags sets. */
#define X86_EFLAGS_DEFINED                                                     \
    (CC_C | CC_P | CC_A | CC_Z | CC_S | TF_MASK | IF_MASK | DF_MASK | CC_O |   \
     IOPL_MASK | NT_MASK | RF_MASK | VM_MASK | AC_MASK | VIF_MASK | VIP_MASK | \
     ID_MASK)

extern bool x86_api_msr_read(CPUX86State *env, uint32_t index, uint64_t *val);
extern bool x86_api_msr_write(CPUX86State *env, uint32_t index, uint64_t val);

static void x86_set_pc(struct uc_struct *uc, uint64_t address)
{
    CPUX86State *env = uc->cpu->env_ptr;

    if (uc->mode == UC_MODE_16) {
        /* Less the CS base, which a CS selector from 0x8000 up had made
         * negative, as a signed 16-bit value, and which is not the
         * selector times 16 in a protected-mode or cached 16-bit segment. */
        env->eip = x86_code_offset(address, env->cs_key);
    } else
        env->eip = address;
}

static uint64_t x86_get_pc(struct uc_struct *uc)
{
    if (uc->mode == UC_MODE_16) {
        return x86_code_address(uc->cpu->env_ptr);
    } else {
        return ((CPUX86State *)uc->cpu->env_ptr)->eip;
    }
}

static void x86_release(void *ctx)
{
    TCGContext *tcg_ctx = (TCGContext *)ctx;
    X86CPU *cpu = (X86CPU *)tcg_ctx->uc->cpu;
    X86CPUClass *xcc = X86_CPU_GET_CLASS(cpu);

    release_common(ctx);

    free(xcc->model);
}

/* The segments a 32-bit or 64-bit engine starts with: flat ones, with the
 * attributes its hidden flags already claim. The load of any one segment
 * register works those flags out again from all of them, so with empty
 * ones the first such load, a write of FS for a thread block for one,
 * turned the stack into a 16-bit one. code is the size attribute of the
 * code segment: D for 32-bit code, L for 64-bit code. */
static void flat_segments(CPUX86State *env, uint32_t code)
{
    int seg;

    for (seg = 0; seg < 6; seg++) {
        env->segs[seg].selector = 0;
        env->segs[seg].base = 0;
        env->segs[seg].limit = X86_FLAT_DATA_LIMIT;
        env->segs[seg].flags = X86_FLAT_DATA_FLAGS;
    }
    env->segs[R_CS].flags = DESC_G_MASK | code | DESC_P_MASK | DESC_S_MASK |
                            DESC_CS_MASK | DESC_R_MASK | DESC_A_MASK;
    /* the five data segments are alike: their bounds are worked out once */
    x86_seg_bounds_update(env, R_ES);
    x86_seg_bounds_update(env, R_CS);
    for (seg = R_SS; seg < 6; seg++) {
        memcpy(env->seg_bounds[seg], env->seg_bounds[R_ES],
               sizeof(env->seg_bounds[seg]));
    }
    env->cs_key = x86_cs_key(env);
}

static void reg_reset(struct uc_struct *uc)
{
    CPUArchState *env = uc->cpu->env_ptr;

    memset(env->regs, 0, sizeof(env->regs));
    memset(env->segs, 0, sizeof(env->segs));
    memset(env->cr, 0, sizeof(env->cr));

    memset(&env->ldt, 0, sizeof(env->ldt));
    memset(&env->gdt, 0, sizeof(env->gdt));
    memset(&env->tr, 0, sizeof(env->tr));
    memset(&env->idt, 0, sizeof(env->idt));

    env->eip = 0;
    cpu_load_eflags(env, 0, -1);
    env->cc_op = CC_OP_EFLAGS;

    /* A process starts in the state FNINIT and the ABIs give it: every
     * x87 exception masked, 64-bit precision, all registers empty, and
     * MXCSR 0x1F80. A zero control word would unmask every exception
     * and select 24-bit precision, and zero tags would mark all eight
     * registers in use, so the first push would overflow the stack. The
     * setters keep SoftFloat's rounding state in step. */
    env->fpstt = 0; /* top of stack index */
    env->fpus = 0;
    for (int i = 0; i < 8; i++) {
        env->fptags[i] = 1; /* 0 = valid, 1 = empty */
    }
    cpu_set_fpuc(env, 0x37f);

    cpu_set_mxcsr(env, 0x1f80);
    /* This hook only adjusts the initial CPU defaults in uc_init_engine.
     * The vector, tile and APX register files are already zero. */
    env->xstate_bv = 0;
    memset(env->dr, 0, sizeof(env->dr));
    env->dr[6] = DR6_FIXED_1;
    env->dr[7] = DR7_FIXED_1;

    /* sysenter registers */
    env->sysenter_cs = 0;
    env->sysenter_esp = 0;
    env->sysenter_eip = 0;
    env->efer = 0;
    env->star = 0;

    env->vm_hsave = 0;

    env->tsc = 0;
    env->tsc_adjust = 0;
    env->tsc_deadline = 0;

    env->mcg_status = 0;
    env->msr_ia32_misc_enable = 0;
    env->msr_ia32_feature_control = 0;
    env->msr_ia32_pasid = 0;

    env->msr_fixed_ctr_ctrl = 0;
    env->msr_global_ctrl = 0;
    env->msr_global_status = 0;
    env->msr_global_ovf_ctrl = 0;
    memset(env->msr_fixed_counters, 0, sizeof(env->msr_fixed_counters));
    memset(env->msr_gp_counters, 0, sizeof(env->msr_gp_counters));
    memset(env->msr_gp_evtsel, 0, sizeof(env->msr_gp_evtsel));

#ifdef TARGET_X86_64
    env->lstar = 0;
    env->cstar = 0;
    env->fmask = 0;
    env->kernelgsbase = 0;
#endif

    // TODO: reset other registers in CPUX86State qemu/target-i386/cpu.h

    // properly initialize internal setup for each mode
    switch (uc->mode) {
    default:
        break;
    case UC_MODE_16:
        env->hflags = 0;
        /* Real mode; ET reads as 1 on every processor since the P6. */
        env->cr[0] = CR0_ET_MASK;
        // undo the damage done by the memset of env->segs above
        // for R_CS, not quite the same as x86_cpu_reset
        cpu_x86_load_seg_cache(env, R_CS, 0, 0, 0xffff,
                               DESC_P_MASK | DESC_S_MASK | DESC_CS_MASK |
                                   DESC_R_MASK | DESC_A_MASK);
        // remainder yields same state as x86_cpu_reset
        load_seg_16_helper(env, R_DS, 0);
        load_seg_16_helper(env, R_ES, 0);
        load_seg_16_helper(env, R_SS, 0);
        load_seg_16_helper(env, R_FS, 0);
        load_seg_16_helper(env, R_GS, 0);

        break;
    case UC_MODE_32:
        env->hflags |= HF_CS32_MASK | HF_SS32_MASK | HF_OSFXSR_MASK;
        flat_segments(env, DESC_B_MASK);
        /* Flat segments need no base added and no bounds checked: the
         * flag that asks for both was left over from the reset to real
         * mode. A load of DS, ES or SS works it out again. */
        env->hflags &= ~HF_ADDSEG_MASK;
        break;
    case UC_MODE_64:
        env->hflags |= HF_CS32_MASK | HF_SS32_MASK | HF_CS64_MASK |
                       HF_LMA_MASK | HF_OSFXSR_MASK;
        env->hflags &= ~(HF_ADDSEG_MASK);
        env->efer |= MSR_EFER_LMA | MSR_EFER_LME; // extended mode activated
        flat_segments(env, DESC_L_MASK);

        /* If we are operating in 64bit mode then add the Long Mode flag
         * to the CPUID feature flag
         */
        env->features[FEAT_8000_0001_EDX] |= CPUID_EXT2_LM;
        break;
    }

    // CR initialization
    switch (uc->mode) {
    case UC_MODE_32:
    case UC_MODE_64: {
        uint32_t cr4 = 0;

        /* As an operating system that enables SSE does, deliver unmasked
         * SIMD exceptions as #XM rather than #UD. */
        if (env->features[FEAT_1_ECX] & CPUID_EXT_XSAVE) {
            cr4 |= CR4_OSFXSR_MASK | CR4_OSXMMEXCPT_MASK | CR4_OSXSAVE_MASK;
        }
        if (env->features[FEAT_7_0_EBX] & CPUID_7_0_EBX_FSGSBASE) {
            cr4 |= CR4_FSGSBASE_MASK;
        }

        /* Protected mode, with x87 errors reported as #MF as an operating
         * system sets it. */
        cpu_x86_update_cr0(env, CR0_PE_MASK | CR0_NE_MASK);
        cpu_x86_update_cr4(env, cr4);
        break;
    }
    default:
        break;
    }
}

/* Register buffers can start at any byte. Keep the public structure
 * layout, including its padding. IDTR and GDTR use only the base and
 * the low 16 bits of the limit. */
static void x86_mmr_read(uint8_t *value, const SegmentCache *reg, int mode,
                         bool base_and_limit_only)
{
    uint8_t *limit = value + offsetof(uc_x86_mmr, limit);
    uint8_t *base = value + offsetof(uc_x86_mmr, base);

    stl_he_p(limit, base_and_limit_only ? (uint16_t)reg->limit : reg->limit);
    stq_he_p(base, mode == UC_MODE_64 ? reg->base : (uint32_t)reg->base);
    if (!base_and_limit_only) {
        stw_he_p(value + offsetof(uc_x86_mmr, selector), reg->selector);
        stl_he_p(value + offsetof(uc_x86_mmr, flags), reg->flags);
    }
}

static void x86_mmr_write(SegmentCache *reg, const uint8_t *value, int mode,
                          bool base_and_limit_only)
{
    uint32_t limit = ldl_he_p(value + offsetof(uc_x86_mmr, limit));
    uint64_t base = ldq_he_p(value + offsetof(uc_x86_mmr, base));

    reg->limit = base_and_limit_only ? (uint16_t)limit : limit;
    reg->base = mode == UC_MODE_64 ? base : (uint32_t)base;
    if (!base_and_limit_only) {
        reg->selector = lduw_he_p(value + offsetof(uc_x86_mmr, selector));
        reg->flags = ldl_he_p(value + offsetof(uc_x86_mmr, flags));
    }
}

/* RDMSR and WRMSR raise #GP for an MSR they do not know, which outside a run
 * jumped through no saved context and crashed: the register API reports such
 * an MSR as an invalid argument, not as a deprecated register, and runs no
 * instruction hook. False for such an MSR. */
static bool x86_msr_read(CPUX86State *env, uint8_t *msr)
{
    uint32_t rid = ldl_he_p(msr + offsetof(uc_x86_msr, rid));
    uint64_t value;

    if (!x86_api_msr_read(env, rid, &value)) {
        return false;
    }
    stq_he_p(msr + offsetof(uc_x86_msr, value), value);
    return true;
}

static bool x86_msr_write(CPUX86State *env, const uint8_t *msr)
{
    uint32_t rid = ldl_he_p(msr + offsetof(uc_x86_msr, rid));
    uint64_t value = ldq_he_p(msr + offsetof(uc_x86_msr, value));

    return x86_api_msr_write(env, rid, value);
}

static bool x86_tilecfg_is_init_state(const uint8_t tilecfg[64])
{
    unsigned int i;

    for (i = 0; i < 64; i++) {
        if (tilecfg[i] != 0) {
            return false;
        }
    }
    return true;
}

/* Keep the register API's subregister views separate from instruction
 * writeback. In particular, an EAX API write in long mode preserves the
 * high half of RAX. Guest instructions that write EAX zero it instead. */
typedef struct X86GprView {
    uint8_t index;
    uint8_t bytes;
    bool high;
    bool long_only;
} X86GprView;

/* Generate both layouts from one list. The last two columns mark
 * high-byte views and registers available only in long mode. */
#define X86_GPR_VIEWS(X)                                                      \
    X(RAX, R_EAX, 8, false, true)                                             \
    X(EAX, R_EAX, 4, false, false)                                            \
    X(AX, R_EAX, 2, false, false)                                             \
    X(AL, R_EAX, 1, false, false)                                             \
    X(AH, R_EAX, 1, true, false)                                              \
    X(RCX, R_ECX, 8, false, true)                                             \
    X(ECX, R_ECX, 4, false, false)                                            \
    X(CX, R_ECX, 2, false, false)                                             \
    X(CL, R_ECX, 1, false, false)                                             \
    X(CH, R_ECX, 1, true, false)                                              \
    X(RDX, R_EDX, 8, false, true)                                             \
    X(EDX, R_EDX, 4, false, false)                                            \
    X(DX, R_EDX, 2, false, false)                                             \
    X(DL, R_EDX, 1, false, false)                                             \
    X(DH, R_EDX, 1, true, false)                                              \
    X(RBX, R_EBX, 8, false, true)                                             \
    X(EBX, R_EBX, 4, false, false)                                            \
    X(BX, R_EBX, 2, false, false)                                             \
    X(BL, R_EBX, 1, false, false)                                             \
    X(BH, R_EBX, 1, true, false)                                              \
    X(RSP, R_ESP, 8, false, true)                                             \
    X(ESP, R_ESP, 4, false, false)                                            \
    X(SP, R_ESP, 2, false, false)                                             \
    X(SPL, R_ESP, 1, false, true)                                             \
    X(RBP, R_EBP, 8, false, true)                                             \
    X(EBP, R_EBP, 4, false, false)                                            \
    X(BP, R_EBP, 2, false, false)                                             \
    X(BPL, R_EBP, 1, false, true)                                             \
    X(RSI, R_ESI, 8, false, true)                                             \
    X(ESI, R_ESI, 4, false, false)                                            \
    X(SI, R_ESI, 2, false, false)                                             \
    X(SIL, R_ESI, 1, false, true)                                             \
    X(RDI, R_EDI, 8, false, true)                                             \
    X(EDI, R_EDI, 4, false, false)                                            \
    X(DI, R_EDI, 2, false, false)                                             \
    X(DIL, R_EDI, 1, false, true)                                             \
    X(R8, 8, 8, false, true)                                                  \
    X(R8D, 8, 4, false, true)                                                 \
    X(R8W, 8, 2, false, true)                                                 \
    X(R8B, 8, 1, false, true)                                                 \
    X(R9, 9, 8, false, true)                                                  \
    X(R9D, 9, 4, false, true)                                                 \
    X(R9W, 9, 2, false, true)                                                 \
    X(R9B, 9, 1, false, true)                                                 \
    X(R10, 10, 8, false, true)                                                \
    X(R10D, 10, 4, false, true)                                               \
    X(R10W, 10, 2, false, true)                                               \
    X(R10B, 10, 1, false, true)                                               \
    X(R11, 11, 8, false, true)                                                \
    X(R11D, 11, 4, false, true)                                               \
    X(R11W, 11, 2, false, true)                                               \
    X(R11B, 11, 1, false, true)                                               \
    X(R12, 12, 8, false, true)                                                \
    X(R12D, 12, 4, false, true)                                               \
    X(R12W, 12, 2, false, true)                                               \
    X(R12B, 12, 1, false, true)                                               \
    X(R13, 13, 8, false, true)                                                \
    X(R13D, 13, 4, false, true)                                               \
    X(R13W, 13, 2, false, true)                                               \
    X(R13B, 13, 1, false, true)                                               \
    X(R14, 14, 8, false, true)                                                \
    X(R14D, 14, 4, false, true)                                               \
    X(R14W, 14, 2, false, true)                                               \
    X(R14B, 14, 1, false, true)                                               \
    X(R15, 15, 8, false, true)                                                \
    X(R15D, 15, 4, false, true)                                               \
    X(R15W, 15, 2, false, true)                                               \
    X(R15B, 15, 1, false, true)

static inline const X86GprView *gpr_view(int mode, unsigned regid)
{
    static const X86GprView views[] = {
#define VIEW(id, n, width, high, ext)                                         \
    [UC_X86_REG_##id] = {n, width, high, ext},
        X86_GPR_VIEWS(VIEW)
#undef VIEW
    };
    if (regid >= ARRAY_SIZE(views) || !views[regid].bytes) {
        return NULL;
    }
    const X86GprView *view = &views[regid];
#ifdef TARGET_X86_64
    if (mode == UC_MODE_64) {
        return view;
    }
#endif
    return !view->long_only && (mode == UC_MODE_32 || mode == UC_MODE_16)
               ? view : NULL;
}

/* Derive the unsized transfer layout here, where CPUX86State is
 * complete. Dword and IP writes need a whole slot. The host's
 * byte order determines where the smaller GPR views start. */
#ifdef TARGET_X86_64
QEMU_BUILD_BUG_ON(sizeof(((CPUX86State *)0)->regs[0]) != sizeof(uint64_t));
QEMU_BUILD_BUG_ON(X86_STATE_ARRAY_OFFSET(regs, 15) + sizeof(uint64_t) - 1 >
                  UINT16_MAX);
QEMU_BUILD_BUG_ON(X86_STATE_ARRAY_OFFSET(xmm_regs, 15) > UINT16_MAX);
QEMU_BUILD_BUG_ON(X86_STATE_ARRAY_OFFSET(segs, R_GS) +
                  offsetof(SegmentCache, base) > UINT16_MAX);
QEMU_BUILD_BUG_ON(offsetof(CPUX86State, eip) > UINT16_MAX);
QEMU_BUILD_BUG_ON(X86_STATE_ARRAY_OFFSET(fpregs, 7) +
                  offsetof(FPReg, d.low) > UINT16_MAX);
QEMU_BUILD_BUG_ON(offsetof(CPUX86State, fpdp) > UINT16_MAX);
#ifdef HOST_WORDS_BIGENDIAN
#define GPR_PART(width, high) ((width) < 4 ? 8 - (width) - (high) : 0)
#else
#define GPR_PART(width, high) (high)
#endif
const X86LiveReg x86_live_regs[UC_X86_REG_ENDING] = {
    [UC_X86_REG_RIP] = {offsetof(CPUX86State, eip), 8, 0},
    [UC_X86_REG_EIP] = {offsetof(CPUX86State, eip), 4, 4},
    [UC_X86_REG_IP] = {offsetof(CPUX86State, eip), 2, 2},
#define SLOT(id, n, width, high, ext)                                         \
    [UC_X86_REG_##id] = {offsetof(CPUX86State, regs[n]) +                     \
                             GPR_PART(width, high),                           \
                         width, ext ? 0 : width},
    X86_GPR_VIEWS(SLOT)
#undef SLOT
#undef GPR_PART
    [UC_X86_REG_FS_BASE] = {offsetof(CPUX86State, segs[R_FS].base), 8, 0},
    [UC_X86_REG_GS_BASE] = {offsetof(CPUX86State, segs[R_GS].base), 8, 0},
    /* Last x87 instruction and operand. Only the saved offset, segment
     * or opcode changes. FPSW and FPCW still use the state handlers. */
    [UC_X86_REG_FIP] = {offsetof(CPUX86State, fpip), 8, 8},
    [UC_X86_REG_FCS] = {offsetof(CPUX86State, fpcs), 2, 2},
    [UC_X86_REG_FDP] = {offsetof(CPUX86State, fpdp), 8, 8},
    [UC_X86_REG_FDS] = {offsetof(CPUX86State, fpds), 2, 2},
    [UC_X86_REG_FOP] = {offsetof(CPUX86State, fpop), 2, 2},
    /* MMn names the physical significand even when x87 TOP is nonzero. */
#define MM_SLOT(i)                                                            \
    [UC_X86_REG_MM0 + (i)] = {offsetof(CPUX86State, fpregs[i].d.low), 8, 8}
    MM_SLOT(0), MM_SLOT(1), MM_SLOT(2), MM_SLOT(3),
    MM_SLOT(4), MM_SLOT(5), MM_SLOT(6), MM_SLOT(7),
#undef MM_SLOT
    /* XMM and YMM expose consecutive host-endian qwords on either
     * host. High vector registers and ZMM writes update XSTATE_BV,
     * so they stay with the regular accessor. */
#define LOW_VECTORS(i)                                                        \
    [UC_X86_REG_XMM0 + (i)] = {offsetof(CPUX86State, xmm_regs[i]), 16,        \
                                (i) < 8 ? 16 : 0},                            \
    [UC_X86_REG_YMM0 + (i)] = {offsetof(CPUX86State, xmm_regs[i]), 32,        \
                                (i) < 8 ? 32 : 0}
    LOW_VECTORS(0), LOW_VECTORS(1), LOW_VECTORS(2), LOW_VECTORS(3),
    LOW_VECTORS(4), LOW_VECTORS(5), LOW_VECTORS(6), LOW_VECTORS(7),
    LOW_VECTORS(8), LOW_VECTORS(9), LOW_VECTORS(10), LOW_VECTORS(11),
    LOW_VECTORS(12), LOW_VECTORS(13), LOW_VECTORS(14), LOW_VECTORS(15),
#undef LOW_VECTORS
};
#endif
#undef X86_GPR_VIEWS

/* XMM, YMM and ZMM expose overlapping low lanes of the same register.
 * Only the first eight XMM/YMM views exist outside long mode. */
static inline unsigned vector_view(int mode, unsigned regid, unsigned *index)
{
    bool full = false;
#ifdef TARGET_X86_64
    full = mode == UC_MODE_64;
#endif
    unsigned count = 1 + (full ? UC_X86_REG_XMM31 : UC_X86_REG_XMM7) -
                     UC_X86_REG_XMM0;
    if (regid - UC_X86_REG_XMM0 < count) {
        *index = regid - UC_X86_REG_XMM0;
        return 2;
    }
    if (regid - UC_X86_REG_YMM0 < count) {
        *index = regid - UC_X86_REG_YMM0;
        return 4;
    }
    if (full && regid - UC_X86_REG_ZMM0 < count) {
        *index = regid - UC_X86_REG_ZMM0;
        return 8;
    }
    return 0;
}

/* Both the register and the public buffer contain host-endian qwords
 * in low-to-high order. The public buffer may be unaligned. */
static inline void read_vector(const ZMMReg *reg, void *value, unsigned lanes)
{
    for (unsigned i = 0; i < lanes; ++i) {
        stq_he_p((uint8_t *)value + i * sizeof(uint64_t), reg->ZMM_Q(i));
    }
}

static inline void write_vector(ZMMReg *reg, const void *value, unsigned lanes)
{
    for (unsigned i = 0; i < lanes; ++i) {
        reg->ZMM_Q(i) = ldq_he_p((const uint8_t *)value + i * sizeof(uint64_t));
    }
}

/* Shared by scalar access and long-mode batches. UC_ERR_ARG means the
 * caller must handle the ID. Propagate size errors for recognized IDs. */
static inline QEMU_ALWAYS_INLINE uc_err
x86_read_state(CPUX86State *env, int mode, unsigned regid,
               void *value, size_t *size)
{
    uc_err ret = UC_ERR_ARG;

    switch (regid) {
    case UC_X86_REG_FPSW: {
        CHECK_REG_TYPE(uint16_t);
        uint16_t fpus = env->fpus;
        fpus = fpus & ~0x3800;
        fpus |= (env->fpstt & 0x7) << 11;
        stw_he_p(value, fpus);
        return ret;
    }
    case UC_X86_REG_FPCW:
        CHECK_REG_TYPE(uint16_t);
        stw_he_p(value, env->fpuc);
        return ret;
    case UC_X86_REG_FPTAG:
        CHECK_REG_TYPE(uint16_t);
        stw_he_p(value, x86_fpu_tag_word(env));
        return ret;
    case UC_X86_REG_FIP:
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->fpip);
        return ret;
    case UC_X86_REG_FCS:
        CHECK_REG_TYPE(uint16_t);
        stw_he_p(value, env->fpcs);
        return ret;
    case UC_X86_REG_FDP:
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->fpdp);
        return ret;
    case UC_X86_REG_FDS:
        CHECK_REG_TYPE(uint16_t);
        stw_he_p(value, env->fpds);
        return ret;
    case UC_X86_REG_FOP:
        CHECK_REG_TYPE(uint16_t);
        stw_he_p(value, env->fpop);
        return ret;
    case UC_X86_REG_K0:
    case UC_X86_REG_K1:
    case UC_X86_REG_K2:
    case UC_X86_REG_K3:
    case UC_X86_REG_K4:
    case UC_X86_REG_K5:
    case UC_X86_REG_K6:
    case UC_X86_REG_K7:
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->opmask_regs[regid - UC_X86_REG_K0]);
        return ret;
    default:
        break;
    }
#ifdef TARGET_X86_64
    if (mode == UC_MODE_64) {
        switch (regid) {
        case UC_X86_REG_MXCSR:
            CHECK_REG_TYPE(uint32_t);
            update_mxcsr_from_sse_status(env);
            stl_he_p(value, env->mxcsr);
            return ret;
        case UC_X86_REG_FS_BASE:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->segs[R_FS].base);
            return ret;
        case UC_X86_REG_GS_BASE:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->segs[R_GS].base);
            return ret;
        }
    }
#endif
    return ret;
}

/* An unsized operation passes NULL internally. Keep its SIZE_MAX
 * placeholder local to each tier so the fast paths neither spill the
 * capacity nor pass its address to the out-of-line special cases. */
static QEMU_NOINLINE uc_err
x86_read_special(CPUX86State *env, int mode, unsigned regid,
                 void *value, size_t *size)
{
    size_t capacity = SIZE_MAX;
    uc_err ret;

    if (!size) {
        size = &capacity;
    }

    ret = x86_read_state(env, mode, regid, value, size);
    if (ret != UC_ERR_ARG) {
        return ret;
    }

    switch (regid) {
    default:
        break;
    case UC_X86_REG_TILECFG:
        CHECK_REG_TYPE(uint8_t[64]);
        memcpy(value, env->xtilecfg, sizeof(env->xtilecfg));
        return ret;
    case UC_X86_REG_TMM0:
    case UC_X86_REG_TMM1:
    case UC_X86_REG_TMM2:
    case UC_X86_REG_TMM3:
    case UC_X86_REG_TMM4:
    case UC_X86_REG_TMM5:
    case UC_X86_REG_TMM6:
    case UC_X86_REG_TMM7:
        CHECK_REG_TYPE(uint8_t[1024]);
        /* a context saved while the tiles were in their initial state does
         * not hold them */
        if (env->xstate_bv & XSTATE_XTILE_DATA_MASK) {
            memcpy(value, env->xtiledata[regid - UC_X86_REG_TMM0], 1024);
        } else {
            memset(value, 0, 1024);
        }
        return ret;
    case UC_X86_REG_MM0:
    case UC_X86_REG_MM1:
    case UC_X86_REG_MM2:
    case UC_X86_REG_MM3:
    case UC_X86_REG_MM4:
    case UC_X86_REG_MM5:
    case UC_X86_REG_MM6:
    case UC_X86_REG_MM7:
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->fpregs[regid - UC_X86_REG_MM0].d.low);
        return ret;
    case UC_X86_REG_ST0:
    case UC_X86_REG_ST1:
    case UC_X86_REG_ST2:
    case UC_X86_REG_ST3:
    case UC_X86_REG_ST4:
    case UC_X86_REG_ST5:
    case UC_X86_REG_ST6:
    case UC_X86_REG_ST7: {
        CHECK_REG_TYPE(char[X86_FP_BYTES]);
        memcpy(value, &FPST(regid - UC_X86_REG_ST0), X86_FP_BYTES);
        return ret;
    }
    }

#ifdef TARGET_X86_64
    if (mode == UC_MODE_64) {
        if (regid >= UC_X86_REG_R16B && regid <= UC_X86_REG_R31B) {
            CHECK_REG_TYPE(uint8_t);
            *(uint8_t *)value =
                READ_BYTE_L(env->apx_regs[regid - UC_X86_REG_R16B]);
            return ret;
        }
        if (regid >= UC_X86_REG_R16W && regid <= UC_X86_REG_R31W) {
            CHECK_REG_TYPE(uint16_t);
            stw_he_p(value, env->apx_regs[regid - UC_X86_REG_R16W]);
            return ret;
        }
        if (regid >= UC_X86_REG_R16D && regid <= UC_X86_REG_R31D) {
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, env->apx_regs[regid - UC_X86_REG_R16D]);
            return ret;
        }
    }
#endif

    switch (mode) {
    default:
        break;
    case UC_MODE_16:
        switch (regid) {
        default:
            break;
        case UC_X86_REG_ES:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_ES].selector);
            return ret;
        case UC_X86_REG_SS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_SS].selector);
            return ret;
        case UC_X86_REG_DS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_DS].selector);
            return ret;
        case UC_X86_REG_FS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_FS].selector);
            return ret;
        case UC_X86_REG_GS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_GS].selector);
            return ret;
        case UC_X86_REG_FS_BASE:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, env->segs[R_FS].base);
            return ret;
        }
        // fall-thru
    case UC_MODE_32:
        switch (regid) {
        default:
            break;
        case UC_X86_REG_CR0:
        case UC_X86_REG_CR1:
        case UC_X86_REG_CR2:
        case UC_X86_REG_CR3:
        case UC_X86_REG_CR4:
            CHECK_REG_TYPE(int32_t);
            stl_he_p(value, env->cr[regid - UC_X86_REG_CR0]);
            break;
        case UC_X86_REG_DR0:
        case UC_X86_REG_DR1:
        case UC_X86_REG_DR2:
        case UC_X86_REG_DR3:
        case UC_X86_REG_DR4:
        case UC_X86_REG_DR5:
        case UC_X86_REG_DR6:
        case UC_X86_REG_DR7:
            CHECK_REG_TYPE(int32_t);
            stl_he_p(value, env->dr[regid - UC_X86_REG_DR0]);
            break;
        case UC_X86_REG_CS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_CS].selector);
            break;
        case UC_X86_REG_DS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_DS].selector);
            break;
        case UC_X86_REG_SS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_SS].selector);
            break;
        case UC_X86_REG_ES:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_ES].selector);
            break;
        case UC_X86_REG_FS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_FS].selector);
            break;
        case UC_X86_REG_GS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_GS].selector);
            break;
        case UC_X86_REG_IDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_read(value, &env->idt, mode, true);
            break;
        case UC_X86_REG_GDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_read(value, &env->gdt, mode, true);
            break;
        case UC_X86_REG_LDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_read(value, &env->ldt, mode, false);
            break;
        case UC_X86_REG_TR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_read(value, &env->tr, mode, false);
            break;
        case UC_X86_REG_MSR:
            CHECK_REG_TYPE(uc_x86_msr);
            if (!x86_msr_read(env, value)) {
                return UC_ERR_ARG;
            }
            break;
        case UC_X86_REG_MXCSR:
            CHECK_REG_TYPE(uint32_t);
            update_mxcsr_from_sse_status(env);
            stl_he_p(value, env->mxcsr);
            break;
        case UC_X86_REG_FS_BASE:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, env->segs[R_FS].base);
            break;
        case UC_X86_REG_XCR0:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->xcr0);
            break;
        }
        break;

#ifdef TARGET_X86_64
    case UC_MODE_64:
        switch (regid) {
        default:
            break;
        case UC_X86_REG_R16:
        case UC_X86_REG_R17:
        case UC_X86_REG_R18:
        case UC_X86_REG_R19:
        case UC_X86_REG_R20:
        case UC_X86_REG_R21:
        case UC_X86_REG_R22:
        case UC_X86_REG_R23:
        case UC_X86_REG_R24:
        case UC_X86_REG_R25:
        case UC_X86_REG_R26:
        case UC_X86_REG_R27:
        case UC_X86_REG_R28:
        case UC_X86_REG_R29:
        case UC_X86_REG_R30:
        case UC_X86_REG_R31:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->apx_regs[regid - UC_X86_REG_R16]);
            break;
        case UC_X86_REG_CR0:
        case UC_X86_REG_CR1:
        case UC_X86_REG_CR2:
        case UC_X86_REG_CR3:
        case UC_X86_REG_CR4:
            CHECK_REG_TYPE(int64_t);
            stq_he_p(value, env->cr[regid - UC_X86_REG_CR0]);
            break;
        case UC_X86_REG_CR8:
            /* The task priority, where MOV to and from CR8 keeps it. */
            CHECK_REG_TYPE(int64_t);
            stq_he_p(value, env->v_tpr);
            break;
        case UC_X86_REG_DR0:
        case UC_X86_REG_DR1:
        case UC_X86_REG_DR2:
        case UC_X86_REG_DR3:
        case UC_X86_REG_DR4:
        case UC_X86_REG_DR5:
        case UC_X86_REG_DR6:
        case UC_X86_REG_DR7:
            CHECK_REG_TYPE(int64_t);
            stq_he_p(value, env->dr[regid - UC_X86_REG_DR0]);
            break;
        case UC_X86_REG_CS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_CS].selector);
            break;
        case UC_X86_REG_DS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_DS].selector);
            break;
        case UC_X86_REG_SS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_SS].selector);
            break;
        case UC_X86_REG_ES:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_ES].selector);
            break;
        case UC_X86_REG_FS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_FS].selector);
            break;
        case UC_X86_REG_GS:
            CHECK_REG_TYPE(int16_t);
            stw_he_p(value, env->segs[R_GS].selector);
            break;
        case UC_X86_REG_IDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_read(value, &env->idt, mode, true);
            break;
        case UC_X86_REG_GDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_read(value, &env->gdt, mode, true);
            break;
        case UC_X86_REG_LDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_read(value, &env->ldt, mode, false);
            break;
        case UC_X86_REG_TR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_read(value, &env->tr, mode, false);
            break;
        case UC_X86_REG_MSR:
            CHECK_REG_TYPE(uc_x86_msr);
            if (!x86_msr_read(env, value)) {
                return UC_ERR_ARG;
            }
            break;
        case UC_X86_REG_XCR0:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, env->xcr0);
            break;
        }
        break;
#endif
    }

    CHECK_RET_DEPRECATE(ret, regid);
    return ret;
}

static inline QEMU_ALWAYS_INLINE uc_err
x86_transfer_fp(CPUX86State *env, unsigned id, void *dst, const void *src,
                size_t *size, bool write)
{
    void *fp = &env->fpregs[id - UC_X86_REG_FP0].d;
    uc_err ret;

    CHECK_REG_TYPE(char[X86_FP_BYTES]);
    if (write) {
        memcpy(fp, src, X86_FP_BYTES);
    } else {
        memcpy(dst, fp, X86_FP_BYTES);
    }
    return ret;
}

/* A live call can already have tried every direct view. Sized calls
 * and saved contexts need the complete checks, including capacity. */
static inline QEMU_ALWAYS_INLINE uc_err
x86_read_value(CPUX86State *env, int mode, unsigned regid, void *value,
               size_t *capacity, bool direct_checked)
{
    size_t unchecked = SIZE_MAX;
    size_t *size = capacity ? capacity : &unchecked;
    uc_err ret = UC_ERR_ARG;

    /* IP and EIP still require the mode check on a table miss. */
    if (direct_checked && regid != UC_X86_REG_IP &&
        regid != UC_X86_REG_EIP) {
        goto other_registers;
    }

    /* PC reads dominate external stepping. Share each width across modes
     * and preserve the checked size contract of uc_reg_read2. */
#ifdef TARGET_X86_64
    if (regid == UC_X86_REG_RIP && mode == UC_MODE_64) {
        CHECK_REG_TYPE(uint64_t);
        stq_he_p(value, env->eip);
        return ret;
    }
#endif
    /* The same shortcut for a 32-bit guest. The general check below costs
     * a 32-bit single step 7%. Keep it second: whichever test comes first
     * is the cheaper one. */
    if (regid == UC_X86_REG_EIP && mode == UC_MODE_32) {
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, env->eip);
        return ret;
    }
    if (regid == UC_X86_REG_EIP || regid == UC_X86_REG_IP) {
        if (mode != UC_MODE_16 && mode != UC_MODE_32 && mode != UC_MODE_64) {
            return UC_ERR_ARG;
        }
        if (regid == UC_X86_REG_EIP) {
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, env->eip);
        } else {
            CHECK_REG_TYPE(uint16_t);
            stw_he_p(value, env->eip);
        }
        return ret;
    }

    const X86GprView *view = gpr_view(mode, regid);
    if (view) {
        target_ulong reg = env->regs[view->index];
        switch (view->bytes) {
        case 1:
            CHECK_REG_TYPE(uint8_t);
            *(uint8_t *)value = view->high ? READ_BYTE_H(reg) : READ_BYTE_L(reg);
            break;
        case 2:
            CHECK_REG_TYPE(uint16_t);
            stw_he_p(value, reg);
            break;
        case 4:
            CHECK_REG_TYPE(uint32_t);
            stl_he_p(value, reg);
            break;
        case 8:
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, reg);
            break;
        default:
            g_assert_not_reached();
        }
        return ret;
    }

other_registers:
    if (regid - UC_X86_REG_FP0 <= UC_X86_REG_FP7 - UC_X86_REG_FP0) {
        return x86_transfer_fp(env, regid, value, NULL, size, false);
    }

    switch (regid) {
    case UC_X86_REG_FLAGS:
        CHECK_REG_TYPE(uint16_t);
        stw_he_p(value, cpu_compute_eflags(env));
        return ret;
    case UC_X86_REG_EFLAGS:
        CHECK_REG_TYPE(uint32_t);
        stl_he_p(value, cpu_compute_eflags(env));
        return ret;
#ifdef TARGET_X86_64
    case UC_X86_REG_RFLAGS:
        if (mode == UC_MODE_64) {
            CHECK_REG_TYPE(uint64_t);
            stq_he_p(value, cpu_compute_eflags(env));
            return ret;
        }
        break;
#endif
    case UC_X86_REG_FPTAG:
        return x86_read_state(env, mode, regid, value, size);
    default:
        break;
    }

    if (direct_checked &&
        regid - UC_X86_REG_ST0 <= UC_X86_REG_ST7 - UC_X86_REG_ST0) {
        regid = UC_X86_REG_FP0 + FPST_INDEX(regid - UC_X86_REG_ST0);
        return x86_transfer_fp(env, regid, value, NULL, size, false);
    }

    unsigned index;
    switch (vector_view(mode, regid, &index)) {
    case 2:
        CHECK_REG_TYPE(uint64_t[2]);
        read_vector(&env->xmm_regs[index], value, 2);
        return ret;
    case 4:
        CHECK_REG_TYPE(uint64_t[4]);
        read_vector(&env->xmm_regs[index], value, 4);
        return ret;
    case 8:
        CHECK_REG_TYPE(uint64_t[8]);
        read_vector(&env->xmm_regs[index], value, 8);
        return ret;
    default:
        /* Live calls can try the same state fields as batches without
         * entering the large special-register handler. */
        if (direct_checked) {
            ret = x86_read_state(env, mode, regid, value, size);
            if (ret != UC_ERR_ARG) {
                return ret;
            }
        }
        return x86_read_special(env, mode, regid, value, capacity);
    }
}

DEFAULT_VISIBILITY
uc_err reg_read(void *_env, int mode, unsigned int regid, void *value,
                size_t *size)
{
    if (unlikely(!size)) {
        return UC_ERR_ARG;
    }
    if (mode & UC_MODE_CONTEXT_REGS) {
        /* An MSR read can need the CPU model, which a context lacks. */
        if (regid == UC_X86_REG_MSR) {
            return UC_ERR_ARG;
        }
        mode &= ~UC_MODE_CONTEXT_REGS;
    }
    return x86_read_value(_env, mode, regid, value, size, false);
}

uc_err x86_read_reg(struct uc_struct *uc, unsigned regid, void *value)
{
    return x86_read_value(uc->cpu->env_ptr, uc->mode, regid, value, NULL,
                          false);
}

/* A segment register write in protected mode reads the descriptor from
 * guest memory and marks it accessed there. Either can fault through the
 * guest's page tables, and a guest fault unwinds to the run that raised it.
 * Outside a run there is none to unwind to, and inside a hook the run on the
 * stack is not this write's to unwind. The load therefore gets a jump buffer
 * of its own; a fault is reported by the write and leaves no exception, and
 * no fault address, in the guest. Nor does it leave the engine's note of an
 * access to unmapped memory, which would stop the run around a hook that
 * made the write. QEMU_NOINLINE keeps the cost of sigsetjmp out of the
 * callers. */
static QEMU_NOINLINE uc_err x86_load_seg_guarded(CPUX86State *env, int seg,
                                                 uint16_t selector)
{
    struct uc_struct *uc = env->uc;
    CPUState *cs = env_cpu(env);
    const target_ulong cr2 = env->cr[2];
    const target_ulong next_eip = env->exception_next_eip;
    const int32_t exception_index = cs->exception_index;
    const int error_code = env->error_code;
    const int is_int = env->exception_is_int;
    const int old_exception = env->old_exception;
    const int can_do_io = cs->can_do_io;
    const uint64_t invalid_addr = uc->invalid_addr;
    const int invalid_error = uc->invalid_error;
    const bool exit_request = cs->exit_request;
    const sig_atomic_t tcg_exit_req = cs->tcg_exit_req;
    const uint16_t icount_high = cs->icount_decr_ptr->u16.high;
    const bool new_pc = uc->skip_sync_pc_on_exit;
    const uint8_t insn_state = cs->uc_insn_state;
    volatile uc_err ret;

    if (uc->nested_level >= UC_MAX_NESTED_LEVEL) {
        return UC_ERR_RESOURCE;
    }
    uc->nested_level++;
    /* The accesses belong to no instruction of the guest that could begin
     * again. A stop or a new PC, which the callback has asked for in front
     * of the write or a hook of these accesses asks for, waits. */
    cs->uc_insn_state = UC_INSN_COMPLETES;
    if (sigsetjmp(uc->jmp_bufs[uc->nested_level - 1], 0) == 0) {
        ret = uc_check_cpu_x86_load_seg(env, seg, selector);
        if (ret == UC_ERR_OK) {
            cpu_x86_load_seg(env, seg, selector);
        }
    } else {
        ret = UC_ERR_EXCEPTION;
        env->cr[2] = cr2;
        env->exception_next_eip = next_eip;
        cs->exception_index = exception_index;
        env->error_code = error_code;
        env->exception_is_int = is_int;
        env->old_exception = old_exception;
        cs->can_do_io = can_do_io;
        uc->invalid_addr = invalid_addr;
        uc->invalid_error = invalid_error;
        uc->skip_sync_pc_on_exit |= new_pc;
        cs->exit_request = exit_request;
        cs->tcg_exit_req = tcg_exit_req;
        cs->icount_decr_ptr->u16.high = icount_high;
        smp_mb();
        if (uc->stop_request || uc->skip_sync_pc_on_exit) {
            break_translation_loop(uc);
        }
    }
    cs->uc_insn_state = insn_state;
    uc->nested_level--;
    /* A run in a callback of that level left the end of the level. */
    uc->publish_run(uc);
    return ret;
}

/* The load of a segment register for the register API. Real mode and
 * virtual-8086 mode read no descriptor, and neither does a null selector:
 * those go without the guard. */
static inline uc_err x86_load_seg_from_api(CPUX86State *env, int seg,
                                           uint16_t selector)
{
    uc_err ret;

    if ((env->cr[0] & CR0_PE_MASK) && !(env->eflags & VM_MASK) &&
        (selector & 0xfffc)) {
        return x86_load_seg_guarded(env, seg, selector);
    }
    ret = uc_check_cpu_x86_load_seg(env, seg, selector);
    if (ret == UC_ERR_OK) {
        cpu_x86_load_seg(env, seg, selector);
    }
    return ret;
}

static inline QEMU_ALWAYS_INLINE uc_err
x86_write_state(CPUX86State *env, int mode, unsigned regid,
                const void *value, size_t *size)
{
    uc_err ret = UC_ERR_ARG;

    switch (regid) {
    case UC_X86_REG_FPSW: {
        CHECK_REG_TYPE(uint16_t);
        uint16_t fpus = lduw_he_p(value);
        env->fpus = fpus & ~0x3800;
        env->fpstt = (fpus >> 11) & 0x7;
        x86_update_x87_exceptions(env);
        return ret;
    }
    case UC_X86_REG_FPCW:
        CHECK_REG_TYPE(uint16_t);
        cpu_set_fpuc(env, lduw_he_p(value));
        return ret;
    case UC_X86_REG_FPTAG:
        CHECK_REG_TYPE(uint16_t);
        x86_set_fpu_tag_word(env, lduw_he_p(value));
        return ret;
    case UC_X86_REG_FIP:
        CHECK_REG_TYPE(uint64_t);
        env->fpip = ldq_he_p(value);
        return ret;
    case UC_X86_REG_FCS:
        CHECK_REG_TYPE(uint16_t);
        env->fpcs = lduw_he_p(value);
        return ret;
    case UC_X86_REG_FDP:
        CHECK_REG_TYPE(uint64_t);
        env->fpdp = ldq_he_p(value);
        return ret;
    case UC_X86_REG_FDS:
        CHECK_REG_TYPE(uint16_t);
        env->fpds = lduw_he_p(value);
        return ret;
    case UC_X86_REG_FOP:
        CHECK_REG_TYPE(uint16_t);
        env->fpop = lduw_he_p(value);
        return ret;
    case UC_X86_REG_K0:
    case UC_X86_REG_K1:
    case UC_X86_REG_K2:
    case UC_X86_REG_K3:
    case UC_X86_REG_K4:
    case UC_X86_REG_K5:
    case UC_X86_REG_K6:
    case UC_X86_REG_K7:
        CHECK_REG_TYPE(uint64_t);
        env->opmask_regs[regid - UC_X86_REG_K0] = ldq_he_p(value);
        env->xstate_bv |= XSTATE_OPMASK_MASK;
        return ret;
    default:
        break;
    }
#ifdef TARGET_X86_64
    if (mode == UC_MODE_64) {
        switch (regid) {
        case UC_X86_REG_MXCSR:
            CHECK_REG_TYPE(uint32_t);
            cpu_set_mxcsr(env, ldl_he_p(value));
            return ret;
        case UC_X86_REG_FS_BASE:
            CHECK_REG_TYPE(uint64_t);
            env->segs[R_FS].base = ldq_he_p(value);
            return ret;
        case UC_X86_REG_GS_BASE:
            CHECK_REG_TYPE(uint64_t);
            env->segs[R_GS].base = ldq_he_p(value);
            return ret;
        }
    }
#endif
    return ret;
}

static QEMU_NOINLINE uc_err
x86_write_special(CPUX86State *env, int mode, unsigned regid,
                  const void *value, size_t *size, int *setpc)
{
    size_t capacity = SIZE_MAX;
    uc_err ret;

    if (!size) {
        size = &capacity;
    }

    ret = x86_write_state(env, mode, regid, value, size);
    if (ret != UC_ERR_ARG) {
        return ret;
    }

    switch (regid) {
    default:
        break;
    case UC_X86_REG_TILECFG:
        CHECK_REG_TYPE(uint8_t[64]);
        memcpy(env->xtilecfg, value, sizeof(env->xtilecfg));
        if (x86_tilecfg_is_init_state(env->xtilecfg)) {
            env->xstate_bv &= ~XSTATE_XTILE_CFG_MASK;
        } else {
            x86_clear_unused_tiles(env);
            env->xstate_bv |= XSTATE_XTILE_CFG_MASK;
        }
        return ret;
    case UC_X86_REG_TMM0:
    case UC_X86_REG_TMM1:
    case UC_X86_REG_TMM2:
    case UC_X86_REG_TMM3:
    case UC_X86_REG_TMM4:
    case UC_X86_REG_TMM5:
    case UC_X86_REG_TMM6:
    case UC_X86_REG_TMM7:
        CHECK_REG_TYPE(uint8_t[1024]);
        x86_clear_unused_tiles(env); /* the others are empty */
        memcpy(env->xtiledata[regid - UC_X86_REG_TMM0], value, 1024);
        env->xstate_bv |= XSTATE_XTILE_DATA_MASK;
        return ret;
    case UC_X86_REG_MM0:
    case UC_X86_REG_MM1:
    case UC_X86_REG_MM2:
    case UC_X86_REG_MM3:
    case UC_X86_REG_MM4:
    case UC_X86_REG_MM5:
    case UC_X86_REG_MM6:
    case UC_X86_REG_MM7:
        CHECK_REG_TYPE(uint64_t);
        /* Raw MMn access changes only the physical significand. Guest
         * MMX instructions also update the exponent and x87 state. */
        env->fpregs[regid - UC_X86_REG_MM0].d.low = ldq_he_p(value);
        return ret;
    case UC_X86_REG_ST0:
    case UC_X86_REG_ST1:
    case UC_X86_REG_ST2:
    case UC_X86_REG_ST3:
    case UC_X86_REG_ST4:
    case UC_X86_REG_ST5:
    case UC_X86_REG_ST6:
    case UC_X86_REG_ST7: {
        CHECK_REG_TYPE(char[X86_FP_BYTES]);
        memcpy(&FPST(regid - UC_X86_REG_ST0), value, X86_FP_BYTES);
        return ret;
    }
    }

#ifdef TARGET_X86_64
    if (mode == UC_MODE_64) {
        if (regid >= UC_X86_REG_R16B && regid <= UC_X86_REG_R31B) {
            CHECK_REG_TYPE(uint8_t);
            WRITE_BYTE_L(env->apx_regs[regid - UC_X86_REG_R16B],
                         *(const uint8_t *)value);
            env->xstate_bv |= XSTATE_APX_MASK;
            return ret;
        }
        if (regid >= UC_X86_REG_R16W && regid <= UC_X86_REG_R31W) {
            CHECK_REG_TYPE(uint16_t);
            WRITE_WORD(env->apx_regs[regid - UC_X86_REG_R16W],
                       lduw_he_p(value));
            env->xstate_bv |= XSTATE_APX_MASK;
            return ret;
        }
        if (regid >= UC_X86_REG_R16D && regid <= UC_X86_REG_R31D) {
            CHECK_REG_TYPE(uint32_t);
            env->apx_regs[regid - UC_X86_REG_R16D] = (uint32_t)ldl_he_p(value);
            env->xstate_bv |= XSTATE_APX_MASK;
            return ret;
        }
    }
#endif

    switch (mode) {
    default:
        break;

    case UC_MODE_16:
        switch (regid) {
        default:
            break;
        case UC_X86_REG_ES:
            CHECK_REG_TYPE(uint16_t);
            load_seg_16_helper(env, R_ES, lduw_he_p(value));
            return ret;
        case UC_X86_REG_SS:
            CHECK_REG_TYPE(uint16_t);
            load_seg_16_helper(env, R_SS, lduw_he_p(value));
            return ret;
        case UC_X86_REG_DS:
            CHECK_REG_TYPE(uint16_t);
            load_seg_16_helper(env, R_DS, lduw_he_p(value));
            return ret;
        case UC_X86_REG_FS:
            CHECK_REG_TYPE(uint16_t);
            load_seg_16_helper(env, R_FS, lduw_he_p(value));
            return ret;
        case UC_X86_REG_GS:
            CHECK_REG_TYPE(uint16_t);
            load_seg_16_helper(env, R_GS, lduw_he_p(value));
            return ret;
        }
        // fall-thru
    case UC_MODE_32:
        switch (regid) {
        default:
            break;
        case UC_X86_REG_CR0:
            CHECK_REG_TYPE(uint32_t);
            cpu_x86_update_cr0(env, (uint32_t)ldl_he_p(value));
            goto write_cr;
        case UC_X86_REG_CR1:
        case UC_X86_REG_CR2:
            CHECK_REG_TYPE(uint32_t);
            goto write_cr;
        case UC_X86_REG_CR3:
            CHECK_REG_TYPE(uint32_t);
            cpu_x86_update_cr3(env, (uint32_t)ldl_he_p(value));
            goto write_cr;
        case UC_X86_REG_CR4:
            CHECK_REG_TYPE(uint32_t);
            cpu_x86_update_cr4(env, (uint32_t)ldl_he_p(value));
        write_cr:
            env->cr[regid - UC_X86_REG_CR0] = (uint32_t)ldl_he_p(value);
            break;
        case UC_X86_REG_DR0:
        case UC_X86_REG_DR1:
        case UC_X86_REG_DR2:
        case UC_X86_REG_DR3:
        case UC_X86_REG_DR4:
        case UC_X86_REG_DR5:
        case UC_X86_REG_DR6:
        case UC_X86_REG_DR7:
            CHECK_REG_TYPE(uint32_t);
            cpu_x86_write_dr(env, regid - UC_X86_REG_DR0,
                             (uint32_t)ldl_he_p(value));
            break;
        case UC_X86_REG_EIP:
            CHECK_REG_TYPE(uint32_t);
            env->eip = (uint32_t)ldl_he_p(value);
            *setpc = 1;
            break;
        case UC_X86_REG_IP:
            CHECK_REG_TYPE(uint16_t);
            env->eip = lduw_he_p(value);
            *setpc = 1;
            break;
        case UC_X86_REG_CS:
            CHECK_REG_TYPE(uint16_t);
            ret = x86_load_seg_from_api(env, R_CS, lduw_he_p(value));
            if (ret) {
                return ret;
            }
            break;
        case UC_X86_REG_DS:
            CHECK_REG_TYPE(uint16_t);
            ret = x86_load_seg_from_api(env, R_DS, lduw_he_p(value));
            if (ret) {
                return ret;
            }
            break;
        case UC_X86_REG_SS:
            CHECK_REG_TYPE(uint16_t);
            ret = x86_load_seg_from_api(env, R_SS, lduw_he_p(value));
            if (ret) {
                return ret;
            }
            break;
        case UC_X86_REG_ES:
            CHECK_REG_TYPE(uint16_t);
            ret = x86_load_seg_from_api(env, R_ES, lduw_he_p(value));
            if (ret) {
                return ret;
            }
            break;
        case UC_X86_REG_FS:
            CHECK_REG_TYPE(uint16_t);
            ret = x86_load_seg_from_api(env, R_FS, lduw_he_p(value));
            if (ret) {
                return ret;
            }
            break;
        case UC_X86_REG_GS:
            CHECK_REG_TYPE(uint16_t);
            ret = x86_load_seg_from_api(env, R_GS, lduw_he_p(value));
            if (ret) {
                return ret;
            }
            break;
        case UC_X86_REG_IDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_write(&env->idt, value, mode, true);
            break;
        case UC_X86_REG_GDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_write(&env->gdt, value, mode, true);
            break;
        case UC_X86_REG_LDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_write(&env->ldt, value, mode, false);
            break;
        case UC_X86_REG_TR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_write(&env->tr, value, mode, false);
            break;
        case UC_X86_REG_MSR:
            CHECK_REG_TYPE(uc_x86_msr);
            if (!x86_msr_write(env, value)) {
                return UC_ERR_ARG;
            }
            break;
        case UC_X86_REG_MXCSR:
            CHECK_REG_TYPE(uint32_t);
            cpu_set_mxcsr(env, ldl_he_p(value));
            break;
            /*
        // Don't think base registers are a "thing" on x86
        case UC_X86_REG_FS_BASE:
            CHECK_REG_TYPE(uint32_t);
            env->segs[R_FS].base = *(uint32_t *)value;
            continue;
        case UC_X86_REG_GS_BASE:
            CHECK_REG_TYPE(uint32_t);
            env->segs[R_GS].base = *(uint32_t *)value;
            continue;
            */
        case UC_X86_REG_XCR0:
            CHECK_REG_TYPE(uint64_t);
            env->xcr0 = ldq_he_p(value);
            cpu_sync_bndcs_hflags(env);
            break;
        }
        break;

#ifdef TARGET_X86_64
    case UC_MODE_64:
        switch (regid) {
        default:
            break;
        case UC_X86_REG_R16:
        case UC_X86_REG_R17:
        case UC_X86_REG_R18:
        case UC_X86_REG_R19:
        case UC_X86_REG_R20:
        case UC_X86_REG_R21:
        case UC_X86_REG_R22:
        case UC_X86_REG_R23:
        case UC_X86_REG_R24:
        case UC_X86_REG_R25:
        case UC_X86_REG_R26:
        case UC_X86_REG_R27:
        case UC_X86_REG_R28:
        case UC_X86_REG_R29:
        case UC_X86_REG_R30:
        case UC_X86_REG_R31:
            CHECK_REG_TYPE(uint64_t);
            env->apx_regs[regid - UC_X86_REG_R16] = ldq_he_p(value);
            env->xstate_bv |= XSTATE_APX_MASK;
            break;
        case UC_X86_REG_CR0:
            CHECK_REG_TYPE(uint64_t);
            cpu_x86_update_cr0(env, ldq_he_p(value) & 0xFFFFFFFF);
            goto write_cr64;
        case UC_X86_REG_CR1:
        case UC_X86_REG_CR2:
            CHECK_REG_TYPE(uint64_t);
        write_cr64:
            env->cr[regid - UC_X86_REG_CR0] = ldq_he_p(value);
            break;
        case UC_X86_REG_CR3:
            CHECK_REG_TYPE(uint64_t);
            cpu_x86_update_cr3(env, ldq_he_p(value) & 0xFFFFFFFF);
            goto write_cr64;
        case UC_X86_REG_CR4:
            CHECK_REG_TYPE(uint64_t);
            cpu_x86_update_cr4(env, ldq_he_p(value) & 0xFFFFFFFF);
            goto write_cr64;
        case UC_X86_REG_CR8:
            /* The task priority, where MOV to and from CR8 keeps it: four
             * bits, as for the instruction. */
            CHECK_REG_TYPE(uint64_t);
            if (ldq_he_p(value) & ~(uint64_t)0x0f) {
                return UC_ERR_ARG;
            }
            env->v_tpr = env->v_intr_tpr = ldq_he_p(value);
            break;
        case UC_X86_REG_DR0:
        case UC_X86_REG_DR1:
        case UC_X86_REG_DR2:
        case UC_X86_REG_DR3:
        case UC_X86_REG_DR4:
        case UC_X86_REG_DR5:
        case UC_X86_REG_DR6:
        case UC_X86_REG_DR7:
            CHECK_REG_TYPE(uint64_t);
            cpu_x86_write_dr(env, regid - UC_X86_REG_DR0, ldq_he_p(value));
            break;
        case UC_X86_REG_EIP:
            CHECK_REG_TYPE(uint32_t);
            env->eip = (uint32_t)ldl_he_p(value);
            *setpc = 1;
            break;
        case UC_X86_REG_IP:
            CHECK_REG_TYPE(uint16_t);
            WRITE_WORD(env->eip, lduw_he_p(value));
            *setpc = 1;
            break;
        case UC_X86_REG_CS:
            CHECK_REG_TYPE(uint16_t);
            env->segs[R_CS].selector = lduw_he_p(value);
            break;
        case UC_X86_REG_DS:
            CHECK_REG_TYPE(uint16_t);
            env->segs[R_DS].selector = lduw_he_p(value);
            break;
        case UC_X86_REG_SS:
            CHECK_REG_TYPE(uint16_t);
            env->segs[R_SS].selector = lduw_he_p(value);
            break;
        case UC_X86_REG_ES:
            CHECK_REG_TYPE(uint16_t);
            env->segs[R_ES].selector = lduw_he_p(value);
            break;
        case UC_X86_REG_FS:
            CHECK_REG_TYPE(uint16_t);
            ret = x86_load_seg_from_api(env, R_FS, lduw_he_p(value));
            if (ret) {
                return ret;
            }
            break;
        case UC_X86_REG_GS:
            CHECK_REG_TYPE(uint16_t);
            ret = x86_load_seg_from_api(env, R_GS, lduw_he_p(value));
            if (ret) {
                return ret;
            }
            break;
        case UC_X86_REG_IDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_write(&env->idt, value, mode, true);
            break;
        case UC_X86_REG_GDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_write(&env->gdt, value, mode, true);
            break;
        case UC_X86_REG_LDTR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_write(&env->ldt, value, mode, false);
            break;
        case UC_X86_REG_TR:
            CHECK_REG_TYPE(uc_x86_mmr);
            x86_mmr_write(&env->tr, value, mode, false);
            break;
        case UC_X86_REG_MSR:
            CHECK_REG_TYPE(uc_x86_msr);
            if (!x86_msr_write(env, value)) {
                return UC_ERR_ARG;
            }
            break;
        case UC_X86_REG_XCR0:
            CHECK_REG_TYPE(uint64_t);
            env->xcr0 = ldq_he_p(value);
            cpu_sync_bndcs_hflags(env);
            break;
        }
        break;
#endif
    }

    CHECK_RET_DEPRECATE(ret, regid);
    return ret;
}

static inline QEMU_ALWAYS_INLINE uc_err
x86_write_value(CPUX86State *env, int mode, unsigned regid, const void *value,
                size_t *capacity, int *setpc, bool direct_checked)
{
    size_t unchecked = SIZE_MAX;
    size_t *size = capacity ? capacity : &unchecked;
    uc_err ret = UC_ERR_ARG;

    const X86GprView *view =
        direct_checked ? NULL : gpr_view(mode, regid);
    if (view) {
        target_ulong *reg = &env->regs[view->index];
        switch (view->bytes) {
        case 1:
            CHECK_REG_TYPE(uint8_t);
            if (view->high) {
                WRITE_BYTE_H(*reg, *(const uint8_t *)value);
            } else {
                WRITE_BYTE_L(*reg, *(const uint8_t *)value);
            }
            break;
        case 2:
            CHECK_REG_TYPE(uint16_t);
            WRITE_WORD(*reg, lduw_he_p(value));
            break;
        case 4:
            CHECK_REG_TYPE(uint32_t);
            if (mode == UC_MODE_64) {
                WRITE_DWORD(*reg, (uint32_t)ldl_he_p(value));
            } else {
                *reg = (uint32_t)ldl_he_p(value);
            }
            break;
        case 8:
            CHECK_REG_TYPE(uint64_t);
            *reg = ldq_he_p(value);
            break;
        default:
            g_assert_not_reached();
        }
        return ret;
    }

    if (regid - UC_X86_REG_FP0 <= UC_X86_REG_FP7 - UC_X86_REG_FP0) {
        return x86_transfer_fp(env, regid, NULL, value, size, true);
    }

    switch (regid) {
    case UC_X86_REG_FLAGS:
        CHECK_REG_TYPE(uint16_t);
        /* the low half, as POPF with a 16-bit operand */
        cpu_load_eflags(env, lduw_he_p(value) & X86_EFLAGS_DEFINED, 0xffff);
        return ret;
    case UC_X86_REG_EFLAGS:
        CHECK_REG_TYPE(uint32_t);
        cpu_load_eflags(env, ldl_he_p(value) & X86_EFLAGS_DEFINED, -1);
        return ret;
#ifdef TARGET_X86_64
    case UC_X86_REG_RIP:
        if (mode == UC_MODE_64) {
            CHECK_REG_TYPE(uint64_t);
            env->eip = ldq_he_p(value);
            *setpc = 1;
            return ret;
        }
        break;
    case UC_X86_REG_RFLAGS:
        if (mode == UC_MODE_64) {
            CHECK_REG_TYPE(uint64_t);
            cpu_load_eflags(env, ldq_he_p(value) & X86_EFLAGS_DEFINED, -1);
            return ret;
        }
        break;
#endif
    case UC_X86_REG_FPTAG:
        return x86_write_state(env, mode, regid, value, size);
    default:
        break;
    }

    if (direct_checked &&
        regid - UC_X86_REG_ST0 <= UC_X86_REG_ST7 - UC_X86_REG_ST0) {
        regid = UC_X86_REG_FP0 + FPST_INDEX(regid - UC_X86_REG_ST0);
        return x86_transfer_fp(env, regid, NULL, value, size, true);
    }

    unsigned index;
    switch (vector_view(mode, regid, &index)) {
    case 2:
        CHECK_REG_TYPE(uint64_t[2]);
        write_vector(&env->xmm_regs[index], value, 2);
        break;
    case 4:
        CHECK_REG_TYPE(uint64_t[4]);
        write_vector(&env->xmm_regs[index], value, 4);
        break;
    case 8:
        CHECK_REG_TYPE(uint64_t[8]);
        write_vector(&env->xmm_regs[index], value, 8);
        break;
    default:
        /* Live calls can try the same state fields as batches without
         * entering the large special-register handler. */
        if (direct_checked) {
            ret = x86_write_state(env, mode, regid, value, size);
            if (ret != UC_ERR_ARG) {
                return ret;
            }
        }
        return x86_write_special(env, mode, regid, value, capacity, setpc);
    }
    if (index >= 16) {
        env->xstate_bv |= XSTATE_Hi16_ZMM_MASK;
    } else if (regid >= UC_X86_REG_ZMM0) {
        env->xstate_bv |= XSTATE_ZMM_Hi256_MASK;
    }
    return ret;
}

/* A context holds the CPU state alone, without the CPU's TLB, its model or
 * the guest's memory, and a write to it keeps to that state. CR0 and CR4,
 * whose updates flush a TLB and read the model, the MSRs and the segment
 * loads that read a descriptor from memory are refused. CR3 and XCR0 are
 * stored, and the restore flushes the TLB and syncs the MPX flags as their
 * updates do; a real-mode segment load leaves the MPX flags to the restore
 * too. */
static uc_err x86_context_write(CPUX86State *env, int mode, unsigned int regid,
                                const void *value, size_t *size, int *setpc)
{
    uc_err ret = UC_ERR_OK;
    int seg;

    switch (regid) {
    default:
        return x86_write_value(env, mode, regid, value, size, setpc, false);
    case UC_X86_REG_CR0:
    case UC_X86_REG_CR4:
    case UC_X86_REG_MSR:
        return UC_ERR_ARG;
    case UC_X86_REG_CR3:
        if (mode == UC_MODE_64) {
            CHECK_REG_TYPE(uint64_t);
            env->cr[3] = ldq_he_p(value);
        } else {
            CHECK_REG_TYPE(uint32_t);
            env->cr[3] = (uint32_t)ldl_he_p(value);
        }
        return ret;
    case UC_X86_REG_XCR0:
        CHECK_REG_TYPE(uint64_t);
        env->xcr0 = ldq_he_p(value);
        return ret;
    case UC_X86_REG_DR0:
    case UC_X86_REG_DR1:
    case UC_X86_REG_DR2:
    case UC_X86_REG_DR3:
    case UC_X86_REG_DR4:
    case UC_X86_REG_DR5:
    case UC_X86_REG_DR6:
    case UC_X86_REG_DR7:
        /* stored: a context has no breakpoints and no model, and the restore
         * arms what DR7 enables and clears the bit that the model lacks */
        if (mode == UC_MODE_64) {
            CHECK_REG_TYPE(uint64_t);
            env->dr[regid - UC_X86_REG_DR0] =
                x86_dr_fixed_bits(regid - UC_X86_REG_DR0, ldq_he_p(value));
        } else {
            CHECK_REG_TYPE(uint32_t);
            env->dr[regid - UC_X86_REG_DR0] =
                x86_dr_fixed_bits(regid - UC_X86_REG_DR0,
                                  (uint32_t)ldl_he_p(value));
        }
        return ret;
    case UC_X86_REG_CS:
        seg = R_CS;
        break;
    case UC_X86_REG_DS:
        seg = R_DS;
        break;
    case UC_X86_REG_SS:
        seg = R_SS;
        break;
    case UC_X86_REG_ES:
        seg = R_ES;
        break;
    case UC_X86_REG_FS:
        seg = R_FS;
        break;
    case UC_X86_REG_GS:
        seg = R_GS;
        break;
    }
    if (mode == UC_MODE_64 && seg != R_FS && seg != R_GS) {
        /* the selector alone */
        return x86_write_value(env, mode, regid, value, size, setpc, false);
    }
    CHECK_REG_TYPE(uint16_t);
    if (mode == UC_MODE_16 && seg != R_CS) {
        uint16_t selector = lduw_he_p(value);
        x86_load_seg_cache_state(env, seg, selector, selector << 4, 0xffff,
                                 X86_NON_CS_FLAGS, false);
    } else if (!(env->cr[0] & CR0_PE_MASK) || (env->eflags & VM_MASK)) {
        /* as cpu_x86_load_seg in real and virtual-8086 mode */
        uint16_t selector = lduw_he_p(value);
        int dpl = (env->eflags & VM_MASK) ? 3 : 0;
        x86_load_seg_cache_state(env, seg, selector, selector << 4, 0xffff,
                                 X86_NON_CS_FLAGS | (dpl << DESC_DPL_SHIFT),
                                 false);
    } else {
        return UC_ERR_ARG;
    }
    return ret;
}

DEFAULT_VISIBILITY
uc_err reg_write(void *_env, int mode, unsigned int regid, const void *value,
                 size_t *size, int *setpc)
{
    if (unlikely(!size)) {
        return UC_ERR_ARG;
    }
    if (mode & UC_MODE_CONTEXT_REGS) {
        return x86_context_write(_env, mode & ~UC_MODE_CONTEXT_REGS, regid,
                                 value, size, setpc);
    }
    return x86_write_value(_env, mode, regid, value, size, setpc, false);
}

uc_err x86_write_reg(struct uc_struct *uc, unsigned regid, const void *value,
                     int *setpc)
{
    return x86_write_value(uc->cpu->env_ptr, uc->mode, regid, value, NULL,
                           setpc, false);
}

#ifdef TARGET_X86_64
/* Common fields in long-mode state transfers after the GPR prefix.
 * High vector registers also update XSTATE_BV and take the general path. */
static inline QEMU_ALWAYS_INLINE bool
x86_batch_field(CPUX86State *env, unsigned id, void *value, bool write)
{
    unsigned index = id - UC_X86_REG_XMM0;
    if (index <= UC_X86_REG_XMM15 - UC_X86_REG_XMM0) {
        if (write) {
            write_vector(&env->xmm_regs[index], value, 2);
        } else {
            read_vector(&env->xmm_regs[index], value, 2);
        }
        return true;
    }
    if (id - UC_X86_REG_FP0 <= UC_X86_REG_FP7 - UC_X86_REG_FP0) {
        size_t capacity = SIZE_MAX;

        return x86_transfer_fp(env, id, value, value, &capacity, write) ==
               UC_ERR_OK;
    }
    if (gpr_view(UC_MODE_64, id)) {
        return false;
    }
    size_t size = SIZE_MAX;

    return (write ? x86_write_state(env, UC_MODE_64, id, value, &size)
                  : x86_read_state(env, UC_MODE_64, id, value, &size)) ==
           UC_ERR_OK;
}
#endif

/* Specialize long-mode batches once. Keep register accesses in order:
 * buffers can overlap, and a later register may alias an earlier one. */
static inline QEMU_ALWAYS_INLINE uc_err
x86_batch(CPUX86State *env, int mode, const int *regs, void *const *vals,
          int count, bool write, int *setpc)
{
#ifdef TARGET_X86_64
    if (mode == UC_MODE_64) {
        /* Consume leading dword and qword runs one ID at a time.
         * A read can replace the next ID. Later aliases go through the
         * ordinary register path in the same order. */
        while (count > 0) {
            const X86GprView *view = gpr_view(UC_MODE_64, *regs);

            if (!view || view->bytes != sizeof(uint32_t)) {
                break;
            }
            /* A dword API write preserves the high half of the register. */
            if (write) {
                WRITE_DWORD(env->regs[view->index], (uint32_t)ldl_he_p(*vals));
            } else {
                stl_he_p(*vals, env->regs[view->index]);
            }
            ++regs;
            ++vals;
            --count;
        }
        while (count > 0) {
            const X86GprView *view = gpr_view(UC_MODE_64, *regs);

            if (!view || view->bytes != sizeof(uint64_t)) {
                break;
            }
            if (write) {
                env->regs[view->index] = ldq_he_p(*vals);
            } else {
                stq_he_p(*vals, env->regs[view->index]);
            }
            ++regs;
            ++vals;
            --count;
        }
    }
#endif
    for (int i = 0; i < count; ++i) {
#ifdef TARGET_X86_64
        if (mode == UC_MODE_64 &&
            x86_batch_field(env, regs[i], vals[i], write)) {
            continue;
        }
#endif
        uc_err err = write ? x86_write_value(env, mode, regs[i], vals[i],
                                             NULL, setpc, false)
                           : x86_read_value(env, mode, regs[i], vals[i], NULL,
                                            false);
        if (err) {
            return err;
        }
    }
    return UC_ERR_OK;
}

static inline QEMU_ALWAYS_INLINE uc_err
x86_legacy_batch(struct uc_struct *uc, const int *regs,
                 void *const *vals, int count, bool write, int *setpc)
{
    CPUX86State *env = uc->cpu->env_ptr;
    int mode = uc->mode;

    /* Both legacy modes have the same dword GPRs. Handle a leading
     * sequence directly, stopping at the first other view. A read may
     * replace a later ID, so consume the IDs one at a time. */
    if (mode == UC_MODE_32 || mode == UC_MODE_16) {
        while (count > 0) {
            const X86GprView *view = gpr_view(UC_MODE_32, *regs);

            if (!view || view->bytes != sizeof(uint32_t)) {
                break;
            }
            if (write) {
                env->regs[view->index] = (uint32_t)ldl_he_p(*vals);
            } else {
                stl_he_p(*vals, env->regs[view->index]);
            }
            ++regs;
            ++vals;
            --count;
        }
    }
    return x86_batch(env, mode, regs, vals, count, write, setpc);
}

uc_err x86_read_batch(struct uc_struct *uc, const int *regs,
                      void *const *vals, int count)
{
    CPUX86State *env = uc->cpu->env_ptr;
    if (unlikely(count == 1)) {
        return x86_read_reg(uc, *regs, *vals);
    }
    if (uc->mode == UC_MODE_64) {
        return x86_batch(env, UC_MODE_64, regs, vals, count, false, NULL);
    }
    return x86_legacy_batch(uc, regs, vals, count, false, NULL);
}

uc_err x86_write_batch(struct uc_struct *uc, const int *regs,
                       void *const *vals, int count, int *setpc)
{
    CPUX86State *env = uc->cpu->env_ptr;
    if (unlikely(count == 1)) {
        return x86_write_reg(uc, *regs, *vals, setpc);
    }
    if (uc->mode == UC_MODE_64) {
        return x86_batch(env, UC_MODE_64, regs, vals, count, true, setpc);
    }
    return x86_legacy_batch(uc, regs, vals, count, true, setpc);
}

#ifdef TARGET_X86_64
/* Keep a narrow loop for the common full-width prefix. Once a dword
 * appears, either width can follow it. A result can change a later ID
 * or capacity, so inspect each entry only when it is reached. */
static inline QEMU_ALWAYS_INLINE uc_err
x86_checked_gprs(CPUX86State *env, const int *regs, void *const *dst,
                 const void *const *src, size_t *sizes, int count,
                 int *pos, bool write, bool qwords_only)
{
    uc_err ret = UC_ERR_OK;
    int i = *pos;

    for (; i < count; ++i) {
        const X86GprView *view = gpr_view(UC_MODE_64, regs[i]);
        size_t *size = sizes + i;

        if (!view || (qwords_only && view->bytes != sizeof(uint64_t))) {
            break;
        }
        if (view->bytes == sizeof(uint64_t)) {
            CHECK_REG_TYPE(uint64_t);
            if (write) {
                env->regs[view->index] = ldq_he_p(src[i]);
            } else {
                stq_he_p(dst[i], env->regs[view->index]);
            }
        } else if (view->bytes == sizeof(uint32_t)) {
            CHECK_REG_TYPE(uint32_t);
            if (write) {
                WRITE_DWORD(env->regs[view->index], (uint32_t)ldl_he_p(src[i]));
            } else {
                stl_he_p(dst[i], env->regs[view->index]);
            }
        } else {
            break;
        }
    }
    *pos = i;
    return ret;
}
#endif

/* A capacity can overlap a register value. Check and update it just
 * before accessing that value, including in a leading run of GPRs. */
static inline QEMU_ALWAYS_INLINE uc_err
x86_checked_batch(struct uc_struct *uc, const int *regs, void *const *dst,
                  const void *const *src, size_t *sizes, int count,
                  bool write, int *setpc)
{
    CPUX86State *env = uc->cpu->env_ptr;
    int mode = uc->mode;
    uc_err ret = UC_ERR_OK;
    int i = 0;

    if (unlikely(count > 0 && !sizes)) {
        return UC_ERR_ARG;
    }
#ifdef TARGET_X86_64
    if (mode == UC_MODE_64) {
        ret = x86_checked_gprs(env, regs, dst, src, sizes, count, &i,
                               write, true);
        if (ret != UC_ERR_OK) {
            return ret;
        }
        ret = x86_checked_gprs(env, regs, dst, src, sizes, count, &i,
                               write, false);
        if (ret != UC_ERR_OK) {
            return ret;
        }
    }
#endif
    if (mode == UC_MODE_16 || mode == UC_MODE_32) {
        for (; i < count; ++i) {
            const X86GprView *view = gpr_view(UC_MODE_32, regs[i]);
            size_t *size = sizes + i;

            if (!view || view->bytes != sizeof(uint32_t)) {
                break;
            }
            CHECK_REG_TYPE(uint32_t);
            if (write) {
                env->regs[view->index] = (uint32_t)ldl_he_p(src[i]);
            } else {
                stl_he_p(dst[i], env->regs[view->index]);
            }
        }
    }

    for (; i < count; ++i) {
        unsigned id = regs[i];

        if (id - UC_X86_REG_FP0 <= UC_X86_REG_FP7 - UC_X86_REG_FP0) {
            ret = x86_transfer_fp(env, id, write ? NULL : dst[i],
                                  write ? src[i] : NULL, sizes + i, write);
            if (ret) {
                break;
            }
            continue;
        }
#ifdef TARGET_X86_64
        if (mode == UC_MODE_64) {
            ret = write ? x86_write_state(env, UC_MODE_64, id, src[i],
                                          sizes + i)
                        : x86_read_state(env, UC_MODE_64, id, dst[i],
                                         sizes + i);
            if (ret == UC_ERR_OK) {
                continue;
            }
            if (ret != UC_ERR_ARG) {
                break;
            }
        }
#endif
        ret = write ? x86_write_value(env, mode, id, src[i], sizes + i,
                                      setpc, false)
                    : x86_read_value(env, mode, id, dst[i], sizes + i, false);
        if (ret) {
            break;
        }
    }
    return ret;
}

uc_err x86_read_batch2(struct uc_struct *uc, const int *regs,
                       void *const *vals, size_t *sizes, int count)
{
    return x86_checked_batch(uc, regs, vals, NULL, sizes, count, false, NULL);
}

uc_err x86_write_batch2(struct uc_struct *uc, const int *regs,
                        const void *const *vals, size_t *sizes, int count,
                        int *setpc)
{
    return x86_checked_batch(uc, regs, NULL, vals, sizes, count, true, setpc);
}

static bool x86_stop_interrupt(struct uc_struct *uc, int intno)
{
    switch (intno) {
    default:
        return false;
    case EXCP06_ILLOP:
        return true;
    }
}

static bool x86_insn_hook_validate(uint32_t insn_enum)
{
    // for x86 we can only hook IN, OUT, SYSCALL, SYSENTER, CPUID, RDTSC, RDTSCP, RDRAND, RDSEED, RDMSR and WRMSR
    if (insn_enum != UC_X86_INS_IN && insn_enum != UC_X86_INS_OUT &&
        insn_enum != UC_X86_INS_SYSCALL && insn_enum != UC_X86_INS_SYSENTER &&
        insn_enum != UC_X86_INS_CPUID && insn_enum != UC_X86_INS_RDTSC &&
        insn_enum != UC_X86_INS_RDTSCP && insn_enum != UC_X86_INS_RDRAND &&
        insn_enum != UC_X86_INS_RDSEED && insn_enum != UC_X86_INS_RDMSR &&
        insn_enum != UC_X86_INS_WRMSR) {
        return false;
    }
    return true;
}

static bool x86_opcode_hook_invalidate(uint32_t op, uint32_t flags)
{
    if (op != UC_TCG_OP_SUB) {
        return false;
    }

    switch (op) {
    case UC_TCG_OP_SUB:

        if ((flags & UC_TCG_OP_FLAG_CMP) && (flags & UC_TCG_OP_FLAG_DIRECT)) {
            return false;
        }

        break;

    default:
        return false;
    }

    return true;
}

static int x86_cpus_init(struct uc_struct *uc, const char *cpu_model)
{

    X86CPU *cpu;

    cpu = cpu_x86_init(uc);
    if (cpu == NULL) {
        return -1;
    }

    return 0;
}

/* Inactive AMX tiles occupy eight KiB. Skip that range unless a saved
 * context still needs its initial zeroes. */
static inline void x86_context_copy(CPUX86State *to, const CPUX86State *from,
                                    size_t size, bool clear_tiles)
{
    const size_t tiles = offsetof(CPUX86State, xtiledata);
    const size_t after = tiles + sizeof(from->xtiledata);

    if (unlikely(from->xstate_bv & XSTATE_XTILE_DATA_MASK)) {
        memcpy(to, from, size);
        return;
    }
    /* For the fixed-size prefix, let libc choose the copy routine.
     * GCC inlines a slower rep movsq for memcpy on some x86 hosts. */
    memmove(to, from, tiles);
    if (clear_tiles) {
        memset(to->xtiledata, 0, sizeof(to->xtiledata));
    }
    memcpy((char *)to + after, (const char *)from + after, size - after);
}

static uc_err x86_context_save(struct uc_struct *uc, uc_context *context)
{
    CPUX86State *saved = (CPUX86State *)context->data;

    /* A serialized image must not carry stale data from the allocator
     * or a previous save. A live tile image overwrites the full area. */
    bool clear_tiles = !context->cleared ||
                       (saved->xstate_bv & XSTATE_XTILE_DATA_MASK);

    x86_context_copy(saved, uc->cpu->env_ptr, context->context_size,
                     clear_tiles);
    context->cleared = true;
    return UC_ERR_OK;
}

/* A raw register restore bypasses the CR setters. A stale code or data
 * translation is observable even when the next PC is unchanged. Keep
 * cached entries for restores within the same address space. */
static uc_err x86_context_restore(struct uc_struct *uc, uc_context *context)
{
    CPUX86State *env = uc->cpu->env_ptr;
    const CPUX86State *saved = (const CPUX86State *)context->data;
    bool was_armed = false, carries = false;
    bool flush;
    int i;

    if (context->arch != uc->arch ||
        context->context_size != uc->cpu_context_size) {
        return UC_ERR_ARG;
    }
    flush = env->cr[0] != saved->cr[0] || env->cr[3] != saved->cr[3] ||
            env->cr[4] != saved->cr[4] || env->a20_mask != saved->a20_mask ||
            env->efer != saved->efer || env->pkru != saved->pkru ||
            ((env->hflags ^ saved->hflags) & (HF_SMM_MASK | HF_LMA_MASK)) ||
            ((env->hflags2 ^ saved->hflags2) & HF2_NPT_MASK) ||
            env->nested_cr3 != saved->nested_cr3 ||
            env->nested_pg_mode != saved->nested_pg_mode;
    /* The breakpoints of the debug registers belong to this engine, not
     * to the context: take down what is armed, and arm what the state
     * that goes in enables. Almost always there is neither. */
    for (i = 0; i < 4; i++) {
        was_armed |= env->cpu_breakpoint[i] != NULL;
        carries |= saved->cpu_breakpoint[i] != NULL;
    }
    if (unlikely(was_armed)) {
        cpu_x86_drop_breakpoints(env);
    }
    x86_context_copy(env, saved, context->context_size, false);
    if (unlikely(env->xstate_bv & XSTATE_XTILE_CFG_MASK)) {
        x86_clear_unused_tiles(env);
    }
    env->dr[7] = x86_dr_value(env, 7, env->dr[7]);
    if (unlikely(carries || (env->dr[7] & 0xff))) {
        cpu_x86_arm_breakpoints(env);
    }
    if (flush) {
        uc->tcg_flush_tlb(uc);
    }
    /* which context register writes leave to the restore */
    cpu_sync_bndcs_hflags(env);
    return UC_ERR_OK;
}

DEFAULT_VISIBILITY
void uc_init(struct uc_struct *uc)
{
    uc->reg_read = reg_read;
    uc->reg_write = reg_write;
    uc->reg_reset = reg_reset;
    uc->release = x86_release;
    uc->set_pc = x86_set_pc;
    uc->get_pc = x86_get_pc;
    uc->stop_interrupt = x86_stop_interrupt;
    uc->insn_hook_validate = x86_insn_hook_validate;
    uc->opcode_hook_invalidate = x86_opcode_hook_invalidate;
    uc->cpus_init = x86_cpus_init;
    uc->cpu_context_size = offsetof(CPUX86State, end_reset_fields);
    uc->context_save = x86_context_save;
    uc->context_restore = x86_context_restore;
    uc_common_init(uc);
}

uc_err x86_read_remaining(struct uc_struct *uc, unsigned regid, void *value)
{
    return x86_read_value(uc->cpu->env_ptr, uc->mode, regid, value, NULL, true);
}

uc_err x86_write_remaining(struct uc_struct *uc, unsigned regid,
                           const void *value, int *setpc)
{
    return x86_write_value(uc->cpu->env_ptr, uc->mode, regid, value, NULL,
                           setpc, true);
}
/* vim: set ts=4 sts=4 sw=4 et:  */
