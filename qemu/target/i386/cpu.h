/* Modified by NeverD contributors, 2027-01-01: physical x87 tags. */
/* Modified by NeverD contributors, 2026-12-30: ZMM lane order. */
/* Modified by NeverD contributors, 2026-12-29: mark stores with an exit check. */
/*
 * i386 virtual CPU header
 *
 *  Copyright (c) 2003 Fabrice Bellard
 * Modified by NeverD contributors, 2026-12-19: cache scalar steps and loop bounds outside CPU snapshots.
 * Modified by NeverD contributors, 2026-12-23: the XSAVE components in use are
 * part of the saved CPU state; a segment cache load for a context's state.
 * Modified by NeverD contributors, 2026-12-24: one test for the canonical form
 * of a system address; the offsets each segment register allows an access;
 * the operand of an x87 image instruction for its helper.
 * Modified by NeverD contributors, 2026-12-25: a store that fails inside a
 * helper leaves from cputlb.c.
 * Modified by NeverD contributors, 2026-12-26: the flat data segments an
 * engine begins with.
 * Modified by NeverD contributors, 2026-12-27: what the interpreter finds in
 * the victim table; what host loops know of the memory they go through; the
 * state begins at a cache line; MXCSR for SSE instructions that the host
 * executes; MPX in use is no part of the block's key.
 * Modified by NeverD contributors, 2026-12-28: the base and the limit of the
 * code segment: cs_key and what is worked out from it; x86_seg_bounds_of;
 * names of flags of CR0 and CR4, and which addresses a register takes; the
 * masks of physical addresses that nobody uses are gone; what DR6 and DR7 hold
 * after a write; the end of an instruction that leaves its block; segments of
 * masked, gathered and state-image operands; the priority of a virtual
 * interrupt and the task priority that holds it back; physical addresses of
 * pages.
 * Modified by NeverD contributors, 2026-12-29: tiles that are not in use; lazy
 * flags of CMP, IMUL, rotates, INC and DEC.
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

#ifndef I386_CPU_H
#define I386_CPU_H

#include "sysemu/tcg.h"
#include "cpu-qom.h"
#include "exec/cpu-defs.h"
#include "scalar.h"

/* The x86 has a strong memory model with some store-after-load re-ordering */
#define TCG_GUEST_DEFAULT_MO      (TCG_MO_ALL & ~TCG_MO_ST_LD)

/* Maximum instruction code size */
#define TARGET_MAX_INSN_SIZE 16

/* support for self modifying code even if the modified instruction is
   close to the modifying instruction */
#define TARGET_HAS_PRECISE_SMC

#ifdef TARGET_X86_64
#define I386_ELF_MACHINE  EM_X86_64
#define ELF_MACHINE_UNAME "x86_64"
#else
#define I386_ELF_MACHINE  EM_386
#define ELF_MACHINE_UNAME "i686"
#endif

enum {
    R_EAX = 0,
    R_ECX = 1,
    R_EDX = 2,
    R_EBX = 3,
    R_ESP = 4,
    R_EBP = 5,
    R_ESI = 6,
    R_EDI = 7,
    R_R8 = 8,
    R_R9 = 9,
    R_R10 = 10,
    R_R11 = 11,
    R_R12 = 12,
    R_R13 = 13,
    R_R14 = 14,
    R_R15 = 15,

    R_AL = 0,
    R_CL = 1,
    R_DL = 2,
    R_BL = 3,
    R_AH = 4,
    R_CH = 5,
    R_DH = 6,
    R_BH = 7,
};

typedef enum X86Seg {
    R_ES = 0,
    R_CS = 1,
    R_SS = 2,
    R_DS = 3,
    R_FS = 4,
    R_GS = 5,
    R_LDTR = 6,
    R_TR = 7,
} X86Seg;

/* segment descriptor fields */
#define DESC_G_SHIFT    23
#define DESC_G_MASK     (1 << DESC_G_SHIFT)
#define DESC_B_SHIFT    22
#define DESC_B_MASK     (1 << DESC_B_SHIFT)
#define DESC_L_SHIFT    21 /* x86_64 only : 64 bit code segment */
#define DESC_L_MASK     (1 << DESC_L_SHIFT)
#define DESC_AVL_SHIFT  20
#define DESC_AVL_MASK   (1 << DESC_AVL_SHIFT)
#define DESC_P_SHIFT    15
#define DESC_P_MASK     (1 << DESC_P_SHIFT)
#define DESC_DPL_SHIFT  13
#define DESC_DPL_MASK   (3 << DESC_DPL_SHIFT)
#define DESC_S_SHIFT    12
#define DESC_S_MASK     (1 << DESC_S_SHIFT)
#define DESC_TYPE_SHIFT 8
#define DESC_TYPE_MASK  (15 << DESC_TYPE_SHIFT)
#define DESC_A_MASK     (1 << 8)

#define DESC_CS_MASK    (1 << 11) /* 1=code segment 0=data segment */
#define DESC_C_MASK     (1 << 10) /* code: conforming */
#define DESC_R_MASK     (1 << 9)  /* code: readable */

#define DESC_E_MASK     (1 << 10) /* data: expansion direction */
#define DESC_W_MASK     (1 << 9)  /* data: writable */

#define DESC_TSS_BUSY_MASK (1 << 9)

/* eflags masks */
#define CC_C    0x0001
#define CC_P    0x0004
#define CC_A    0x0010
#define CC_Z    0x0040
#define CC_S    0x0080
#define CC_O    0x0800

/* Four-bit conditions used by Jcc, CMOVcc and CMPccXADD. */
#define X86_CONDITION_MASK 0xf
#define X86_CONDITION_B 0x2
#define X86_CONDITION_E 0x4
#define X86_CONDITION_NE 0x5
#define X86_CONDITION_A 0x7
#define X86_CONDITION_L 0xc
#define X86_CONDITION_G 0xf

static inline bool x86_condition_holds(uint32_t condition, uint32_t flags)
{
    const bool overflow = (flags & CC_O) != 0;
    const bool carry = (flags & CC_C) != 0;
    const bool zero = (flags & CC_Z) != 0;
    const bool sign = (flags & CC_S) != 0;
    const bool parity = (flags & CC_P) != 0;

    switch (condition & X86_CONDITION_MASK) {
    case 0x0:
        return overflow;
    case 0x1:
        return !overflow;
    case X86_CONDITION_B:
        return carry;
    case 0x3:
        return !carry;
    case X86_CONDITION_E:
        return zero;
    case X86_CONDITION_NE:
        return !zero;
    case 0x6:
        return carry || zero;
    case X86_CONDITION_A:
        return !carry && !zero;
    case 0x8:
        return sign;
    case 0x9:
        return !sign;
    case 0xa:
        return parity;
    case 0xb:
        return !parity;
    case X86_CONDITION_L:
        return sign != overflow;
    case 0xd:
        return sign == overflow;
    case 0xe:
        return zero || sign != overflow;
    case X86_CONDITION_G:
        return !zero && sign == overflow;
    default:
        g_assert_not_reached();
    }
}

#define TF_SHIFT   8
#define IOPL_SHIFT 12
#define VM_SHIFT   17

#define TF_MASK                 0x00000100
#define IF_MASK                 0x00000200
#define DF_MASK                 0x00000400
#define IOPL_MASK               0x00003000
#define NT_MASK                 0x00004000
#define RF_MASK                 0x00010000
#define VM_MASK                 0x00020000
#define AC_MASK                 0x00040000
#define VIF_MASK                0x00080000
#define VIP_MASK                0x00100000
#define ID_MASK                 0x00200000

/* hidden flags - used internally by qemu to represent additional cpu
   states. Only the INHIBIT_IRQ, SMM and SVMI are not redundant. We
   avoid using the IOPL_MASK, TF_MASK, VM_MASK and AC_MASK bit
   positions to ease oring with eflags. */
/* current cpl */
/* x87 status word bits */
#define FPUS_IE (1 << 0)
#define FPUS_DE (1 << 1)
#define FPUS_ZE (1 << 2)
#define FPUS_OE (1 << 3)
#define FPUS_UE (1 << 4)
#define FPUS_PE (1 << 5)
#define FPUS_SF (1 << 6)
#define FPUS_SE (1 << 7)
#define FPUS_C1 (1 << 9)
#define FPUS_C2 (1 << 10)
#define FPUS_B  (1 << 15)

#define HF_CPL_SHIFT         0
#define HF_X87_EXC_SHIFT     2 /* FCW unmasks an x87 exception */
/* true if hardware interrupts must be disabled for next instruction */
#define HF_INHIBIT_IRQ_SHIFT 3
/* 16 or 32 segments */
#define HF_CS32_SHIFT        4
#define HF_SS32_SHIFT        5
/* zero base for DS, ES and SS : can be '0' only in 32 bit CS segment */
#define HF_ADDSEG_SHIFT      6
/* copy of CR0.PE (protected mode) */
#define HF_PE_SHIFT          7
#define HF_TF_SHIFT          8 /* must be same as eflags */
#define HF_MP_SHIFT          9 /* the order must be MP, EM, TS */
#define HF_EM_SHIFT         10
#define HF_TS_SHIFT         11
#define HF_IOPL_SHIFT       12 /* must be same as eflags */
#define HF_LMA_SHIFT        14 /* only used on x86_64: long mode active */
#define HF_CS64_SHIFT       15 /* only used on x86_64: 64 bit code segment  */
#define HF_RF_SHIFT         16 /* must be same as eflags */
#define HF_VM_SHIFT         17 /* must be same as eflags */
#define HF_AC_SHIFT         18 /* must be same as eflags */
#define HF_SMM_SHIFT        19 /* CPU in SMM mode */
#define HF_SVME_SHIFT       20 /* SVME enabled (copy of EFER.SVME) */
#define HF_GUEST_SHIFT      21 /* SVM intercepts are active */
#define HF_OSFXSR_SHIFT     22 /* CR4.OSFXSR */
#define HF_SMAP_SHIFT       23 /* CR4.SMAP */
#define HF_IOBPT_SHIFT      24 /* an io breakpoint enabled */
#define HF_MPX_EN_SHIFT     25 /* MPX Enabled (CR4+XCR0+BNDCFGx) */
#define HF_MXCSR_SHIFT      26 /* MXCSR rounds not to nearest, DAZ or FZ */
#define HF_AVX_EN_SHIFT     27 /* CR4.OSXSAVE and XCR0.SSE/YMM */
#define HF_APX_EN_SHIFT     28 /* APX_F, CR4.OSXSAVE and XCR0[19] */
#define HF_AVX512_EN_SHIFT  29 /* AVX-512F, CR4.OSXSAVE and full XCR0 state */
#define HF_AMX_EN_SHIFT     30 /* AMX-TILE, CR4.OSXSAVE and XCR0[18:17] */
#define HF_SIMD_EXC_SHIFT   31 /* MXCSR unmasks a SIMD exception */

#define HF_CPL_MASK          (3 << HF_CPL_SHIFT)
#define HF_X87_EXC_MASK      (1 << HF_X87_EXC_SHIFT)
#define HF_INHIBIT_IRQ_MASK  (1 << HF_INHIBIT_IRQ_SHIFT)
#define HF_CS32_MASK         (1 << HF_CS32_SHIFT)
#define HF_SS32_MASK         (1 << HF_SS32_SHIFT)
#define HF_ADDSEG_MASK       (1 << HF_ADDSEG_SHIFT)
#define HF_PE_MASK           (1 << HF_PE_SHIFT)
#define HF_TF_MASK           (1 << HF_TF_SHIFT)
#define HF_MP_MASK           (1 << HF_MP_SHIFT)
#define HF_EM_MASK           (1 << HF_EM_SHIFT)
#define HF_TS_MASK           (1 << HF_TS_SHIFT)
#define HF_IOPL_MASK         (3 << HF_IOPL_SHIFT)
#define HF_LMA_MASK          (1 << HF_LMA_SHIFT)
#define HF_CS64_MASK         (1 << HF_CS64_SHIFT)
#define HF_RF_MASK           (1 << HF_RF_SHIFT)
#define HF_VM_MASK           (1 << HF_VM_SHIFT)
#define HF_AC_MASK           (1 << HF_AC_SHIFT)
#define HF_SMM_MASK          (1 << HF_SMM_SHIFT)
#define HF_SVME_MASK         (1 << HF_SVME_SHIFT)
#define HF_GUEST_MASK        (1 << HF_GUEST_SHIFT)
#define HF_OSFXSR_MASK       (1 << HF_OSFXSR_SHIFT)
#define HF_SMAP_MASK         (1 << HF_SMAP_SHIFT)
#define HF_IOBPT_MASK        (1 << HF_IOBPT_SHIFT)
#define HF_MPX_EN_MASK       (1 << HF_MPX_EN_SHIFT)
#define HF_MXCSR_MASK        (1 << HF_MXCSR_SHIFT)
#define HF_AVX_EN_MASK       (1 << HF_AVX_EN_SHIFT)
#define HF_APX_EN_MASK       (1 << HF_APX_EN_SHIFT)
#define HF_AVX512_EN_MASK    (1 << HF_AVX512_EN_SHIFT)
#define HF_AMX_EN_MASK       (1U << HF_AMX_EN_SHIFT)
#define HF_SIMD_EXC_MASK     (1U << HF_SIMD_EXC_SHIFT)

/* hflags2 */

#define HF2_GIF_SHIFT            0 /* if set CPU takes interrupts */
#define HF2_HIF_SHIFT            1 /* value of IF_MASK when entering SVM */
#define HF2_NMI_SHIFT            2 /* CPU serving NMI */
#define HF2_VINTR_SHIFT          3 /* value of V_INTR_MASKING bit */
#define HF2_SMM_INSIDE_NMI_SHIFT 4 /* CPU serving SMI nested inside NMI */
#define HF2_MPX_PR_SHIFT         5 /* BNDCFGx.BNDPRESERVE */
#define HF2_NPT_SHIFT            6 /* Nested Paging enabled */
#define HF2_IGNNE_SHIFT          7 /* Ignore CR0.NE=0 */
#define HF2_MPX_IU_SHIFT         8 /* BND registers in-use */

#define HF2_GIF_MASK            (1 << HF2_GIF_SHIFT)
#define HF2_HIF_MASK            (1 << HF2_HIF_SHIFT)
#define HF2_NMI_MASK            (1 << HF2_NMI_SHIFT)
#define HF2_VINTR_MASK          (1 << HF2_VINTR_SHIFT)
#define HF2_SMM_INSIDE_NMI_MASK (1 << HF2_SMM_INSIDE_NMI_SHIFT)
#define HF2_MPX_PR_MASK         (1 << HF2_MPX_PR_SHIFT)
#define HF2_NPT_MASK            (1 << HF2_NPT_SHIFT)
#define HF2_IGNNE_MASK          (1 << HF2_IGNNE_SHIFT)
#define HF2_MPX_IU_MASK         (1 << HF2_MPX_IU_SHIFT)

#define CR0_PE_SHIFT 0
#define CR0_MP_SHIFT 1

#define CR0_PE_MASK  (1U << 0)
#define CR0_MP_MASK  (1U << 1)
#define CR0_EM_MASK  (1U << 2)
#define CR0_TS_MASK  (1U << 3)
#define CR0_ET_MASK  (1U << 4)
#define CR0_NE_MASK  (1U << 5)
#define CR0_WP_MASK  (1U << 16)
#define CR0_AM_MASK  (1U << 18)
#define CR0_NW_MASK  (1U << 29)
#define CR0_CD_MASK  (1U << 30)
#define CR0_PG_MASK  (1U << 31)

#define CR4_VME_MASK  (1U << 0)
#define CR4_PVI_MASK  (1U << 1)
#define CR4_TSD_MASK  (1U << 2)
#define CR4_DE_MASK   (1U << 3)
#define CR4_PSE_MASK  (1U << 4)
#define CR4_PAE_MASK  (1U << 5)
#define CR4_MCE_MASK  (1U << 6)
#define CR4_PGE_MASK  (1U << 7)
#define CR4_PCE_MASK  (1U << 8)
#define CR4_OSFXSR_SHIFT 9
#define CR4_OSFXSR_MASK (1U << CR4_OSFXSR_SHIFT)
#define CR4_OSXMMEXCPT_MASK  (1U << 10)
#define CR4_UMIP_MASK   (1U << 11)
#define CR4_LA57_MASK   (1U << 12)
#define CR4_VMXE_MASK   (1U << 13)
#define CR4_SMXE_MASK   (1U << 14)
#define CR4_FSGSBASE_MASK (1U << 16)
#define CR4_PCIDE_MASK  (1U << 17)
#define CR4_OSXSAVE_MASK (1U << 18)
#define CR4_SMEP_MASK   (1U << 20)
#define CR4_SMAP_MASK   (1U << 21)
#define CR4_PKE_MASK   (1U << 22)

#define DR6_BD          (1 << 13)
#define DR6_BS          (1 << 14)
#define DR6_BT          (1 << 15)
#define DR6_FIXED_1     0xffff0ff0
#define DR6_FIXED_0     0x00001000

#define DR7_GD          (1 << 13)
#define DR7_TYPE_SHIFT  16
#define DR7_LEN_SHIFT   18
#define DR7_FIXED_1     0x00000400
#define DR7_FIXED_0     0x0000d000
#define DR7_RTM         (1 << 11)
#define DR7_GLOBAL_BP_MASK   0xaa
#define DR7_LOCAL_BP_MASK    0x55
#define DR7_MAX_BP           4
#define DR7_TYPE_BP_INST     0x0
#define DR7_TYPE_DATA_WR     0x1
#define DR7_TYPE_IO_RW       0x2
#define DR7_TYPE_DATA_RW     0x3

#define PG_PRESENT_BIT  0
#define PG_RW_BIT       1
#define PG_USER_BIT     2
#define PG_PWT_BIT      3
#define PG_PCD_BIT      4
#define PG_ACCESSED_BIT 5
#define PG_DIRTY_BIT    6
#define PG_PSE_BIT      7
#define PG_GLOBAL_BIT   8
#define PG_PSE_PAT_BIT  12
#define PG_PKRU_BIT     59
#define PG_NX_BIT       63

#define PG_PRESENT_MASK  (1 << PG_PRESENT_BIT)
#define PG_RW_MASK       (1 << PG_RW_BIT)
#define PG_USER_MASK     (1 << PG_USER_BIT)
#define PG_PWT_MASK      (1 << PG_PWT_BIT)
#define PG_PCD_MASK      (1 << PG_PCD_BIT)
#define PG_ACCESSED_MASK (1 << PG_ACCESSED_BIT)
#define PG_DIRTY_MASK    (1 << PG_DIRTY_BIT)
#define PG_PSE_MASK      (1 << PG_PSE_BIT)
#define PG_GLOBAL_MASK   (1 << PG_GLOBAL_BIT)
#define PG_PSE_PAT_MASK  (1 << PG_PSE_PAT_BIT)
#define PG_ADDRESS_MASK  0x000ffffffffff000LL
#define PG_HI_USER_MASK  0x7ff0000000000000LL
#define PG_PKRU_MASK     (15ULL << PG_PKRU_BIT)
#define PG_NX_MASK       (1ULL << PG_NX_BIT)

#define PG_ERROR_W_BIT     1

#define PG_ERROR_P_MASK    0x01
#define PG_ERROR_W_MASK    (1 << PG_ERROR_W_BIT)
#define PG_ERROR_U_MASK    0x04
#define PG_ERROR_RSVD_MASK 0x08
#define PG_ERROR_I_D_MASK  0x10
#define PG_ERROR_PK_MASK   0x20

#define MCG_CTL_P       (1ULL<<8)   /* MCG_CAP register available */
#define MCG_SER_P       (1ULL<<24) /* MCA recovery/new status bits */
#define MCG_LMCE_P      (1ULL<<27) /* Local Machine Check Supported */

#define MCE_CAP_DEF     (MCG_CTL_P|MCG_SER_P)
#define MCE_BANKS_DEF   10

#define MCG_CAP_BANKS_MASK 0xff

#define MCG_STATUS_RIPV (1ULL<<0)   /* restart ip valid */
#define MCG_STATUS_EIPV (1ULL<<1)   /* ip points to correct instruction */
#define MCG_STATUS_MCIP (1ULL<<2)   /* machine check in progress */
#define MCG_STATUS_LMCE (1ULL<<3)   /* Local MCE signaled */

#define MCG_EXT_CTL_LMCE_EN (1ULL<<0) /* Local MCE enabled */

#define MCI_STATUS_VAL   (1ULL<<63)  /* valid error */
#define MCI_STATUS_OVER  (1ULL<<62)  /* previous errors lost */
#define MCI_STATUS_UC    (1ULL<<61)  /* uncorrected error */
#define MCI_STATUS_EN    (1ULL<<60)  /* error enabled */
#define MCI_STATUS_MISCV (1ULL<<59)  /* misc error reg. valid */
#define MCI_STATUS_ADDRV (1ULL<<58)  /* addr reg. valid */
#define MCI_STATUS_PCC   (1ULL<<57)  /* processor context corrupt */
#define MCI_STATUS_S     (1ULL<<56)  /* Signaled machine check */
#define MCI_STATUS_AR    (1ULL<<55)  /* Action required */

/* MISC register defines */
#define MCM_ADDR_SEGOFF  0      /* segment offset */
#define MCM_ADDR_LINEAR  1      /* linear address */
#define MCM_ADDR_PHYS    2      /* physical address */
#define MCM_ADDR_MEM     3      /* memory address */
#define MCM_ADDR_GENERIC 7      /* generic */

#define MSR_IA32_TSC                    0x10
#define MSR_IA32_APICBASE               0x1b
#define MSR_IA32_APICBASE_BSP           (1<<8)
#define MSR_IA32_APICBASE_ENABLE        (1<<11)
#define MSR_IA32_APICBASE_EXTD          (1 << 10)
#define MSR_IA32_APICBASE_BASE          (0xfffffU<<12)
#define MSR_IA32_FEATURE_CONTROL        0x0000003a
#define MSR_TSC_ADJUST                  0x0000003b
#define MSR_IA32_SPEC_CTRL              0x48
#define MSR_VIRT_SSBD                   0xc001011f
#define MSR_IA32_PRED_CMD               0x49
#define MSR_IA32_UCODE_REV              0x8b
#define MSR_IA32_CORE_CAPABILITY        0xcf

#define MSR_IA32_ARCH_CAPABILITIES      0x10a
#define ARCH_CAP_TSX_CTRL_MSR		(1<<7)

#define MSR_IA32_TSX_CTRL		0x122
#define MSR_IA32_TSCDEADLINE            0x6e0

#define FEATURE_CONTROL_LOCKED                    (1<<0)
#define FEATURE_CONTROL_VMXON_ENABLED_OUTSIDE_SMX (1<<2)
#define FEATURE_CONTROL_LMCE                      (1<<20)

#define MSR_P6_PERFCTR0                 0xc1

#define MSR_IA32_SMBASE                 0x9e
#define MSR_SMI_COUNT                   0x34
#define MSR_MTRRcap                     0xfe
#define MSR_MTRRcap_VCNT                8
#define MSR_MTRRcap_FIXRANGE_SUPPORT    (1 << 8)
#define MSR_MTRRcap_WC_SUPPORTED        (1 << 10)

#define MSR_IA32_SYSENTER_CS            0x174
#define MSR_IA32_SYSENTER_ESP           0x175
#define MSR_IA32_SYSENTER_EIP           0x176

#define MSR_MCG_CAP                     0x179
#define MSR_MCG_STATUS                  0x17a
#define MSR_MCG_CTL                     0x17b
#define MSR_MCG_EXT_CTL                 0x4d0

#define MSR_P6_EVNTSEL0                 0x186

#define MSR_IA32_PERF_STATUS            0x198

#define MSR_IA32_MISC_ENABLE            0x1a0
/* Indicates good rep/movs microcode on some processors: */
#define MSR_IA32_MISC_ENABLE_DEFAULT    1
#define MSR_IA32_MISC_ENABLE_MWAIT      (1ULL << 18)

#define MSR_MTRRphysBase(reg)           (0x200 + 2 * (reg))
#define MSR_MTRRphysMask(reg)           (0x200 + 2 * (reg) + 1)

#define MSR_MTRRphysIndex(addr)         ((((addr) & ~1u) - 0x200) / 2)

#define MSR_MTRRfix64K_00000            0x250
#define MSR_MTRRfix16K_80000            0x258
#define MSR_MTRRfix16K_A0000            0x259
#define MSR_MTRRfix4K_C0000             0x268
#define MSR_MTRRfix4K_C8000             0x269
#define MSR_MTRRfix4K_D0000             0x26a
#define MSR_MTRRfix4K_D8000             0x26b
#define MSR_MTRRfix4K_E0000             0x26c
#define MSR_MTRRfix4K_E8000             0x26d
#define MSR_MTRRfix4K_F0000             0x26e
#define MSR_MTRRfix4K_F8000             0x26f

#define MSR_PAT                         0x277

#define MSR_MTRRdefType                 0x2ff

#define MSR_CORE_PERF_FIXED_CTR0        0x309
#define MSR_CORE_PERF_FIXED_CTR1        0x30a
#define MSR_CORE_PERF_FIXED_CTR2        0x30b
#define MSR_CORE_PERF_FIXED_CTR_CTRL    0x38d
#define MSR_CORE_PERF_GLOBAL_STATUS     0x38e
#define MSR_CORE_PERF_GLOBAL_CTRL       0x38f
#define MSR_CORE_PERF_GLOBAL_OVF_CTRL   0x390

#define MSR_MC0_CTL                     0x400
#define MSR_MC0_STATUS                  0x401
#define MSR_MC0_ADDR                    0x402
#define MSR_MC0_MISC                    0x403

#define MSR_IA32_RTIT_OUTPUT_BASE       0x560
#define MSR_IA32_RTIT_OUTPUT_MASK       0x561
#define MSR_IA32_RTIT_CTL               0x570
#define MSR_IA32_RTIT_STATUS            0x571
#define MSR_IA32_RTIT_CR3_MATCH         0x572
#define MSR_IA32_RTIT_ADDR0_A           0x580
#define MSR_IA32_RTIT_ADDR0_B           0x581
#define MSR_IA32_RTIT_ADDR1_A           0x582
#define MSR_IA32_RTIT_ADDR1_B           0x583
#define MSR_IA32_RTIT_ADDR2_A           0x584
#define MSR_IA32_RTIT_ADDR2_B           0x585
#define MSR_IA32_RTIT_ADDR3_A           0x586
#define MSR_IA32_RTIT_ADDR3_B           0x587
#define MAX_RTIT_ADDRS                  8

#define MSR_EFER                        0xc0000080

#define MSR_EFER_SCE   (1 << 0)
#define MSR_EFER_LME   (1 << 8)
#define MSR_EFER_LMA   (1 << 10)
#define MSR_EFER_NXE   (1 << 11)
#define MSR_EFER_SVME  (1 << 12)
#define MSR_EFER_FFXSR (1 << 14)

#define MSR_STAR                        0xc0000081
#define MSR_LSTAR                       0xc0000082
#define MSR_CSTAR                       0xc0000083
#define MSR_FMASK                       0xc0000084
#define MSR_FSBASE                      0xc0000100
#define MSR_GSBASE                      0xc0000101
#define MSR_KERNELGSBASE                0xc0000102
#define MSR_TSC_AUX                     0xc0000103

#define MSR_VM_HSAVE_PA                 0xc0010117

#define MSR_IA32_BNDCFGS                0x00000d90
#define MSR_IA32_PASID                  0x00000d93
#define MSR_IA32_XSS                    0x00000da0
#define MSR_IA32_UMWAIT_CONTROL         0xe1

#define MSR_IA32_VMX_BASIC              0x00000480
#define MSR_IA32_VMX_PINBASED_CTLS      0x00000481
#define MSR_IA32_VMX_PROCBASED_CTLS     0x00000482
#define MSR_IA32_VMX_EXIT_CTLS          0x00000483
#define MSR_IA32_VMX_ENTRY_CTLS         0x00000484
#define MSR_IA32_VMX_MISC               0x00000485
#define MSR_IA32_VMX_CR0_FIXED0         0x00000486
#define MSR_IA32_VMX_CR0_FIXED1         0x00000487
#define MSR_IA32_VMX_CR4_FIXED0         0x00000488
#define MSR_IA32_VMX_CR4_FIXED1         0x00000489
#define MSR_IA32_VMX_VMCS_ENUM          0x0000048a
#define MSR_IA32_VMX_PROCBASED_CTLS2    0x0000048b
#define MSR_IA32_VMX_EPT_VPID_CAP       0x0000048c
#define MSR_IA32_VMX_TRUE_PINBASED_CTLS  0x0000048d
#define MSR_IA32_VMX_TRUE_PROCBASED_CTLS 0x0000048e
#define MSR_IA32_VMX_TRUE_EXIT_CTLS      0x0000048f
#define MSR_IA32_VMX_TRUE_ENTRY_CTLS     0x00000490
#define MSR_IA32_VMX_VMFUNC             0x00000491

#define XSTATE_FP_BIT                   0
#define XSTATE_SSE_BIT                  1
#define XSTATE_YMM_BIT                  2
#define XSTATE_BNDREGS_BIT              3
#define XSTATE_BNDCSR_BIT               4
#define XSTATE_OPMASK_BIT               5
#define XSTATE_ZMM_Hi256_BIT            6
#define XSTATE_Hi16_ZMM_BIT             7
#define XSTATE_PKRU_BIT                 9
#define XSTATE_XTILE_CFG_BIT            17
#define XSTATE_XTILE_DATA_BIT           18
#define XSTATE_APX_BIT                  19

#define XSTATE_FP_MASK                  (1ULL << XSTATE_FP_BIT)
#define XSTATE_SSE_MASK                 (1ULL << XSTATE_SSE_BIT)
#define XSTATE_YMM_MASK                 (1ULL << XSTATE_YMM_BIT)
#define XSTATE_BNDREGS_MASK             (1ULL << XSTATE_BNDREGS_BIT)
#define XSTATE_BNDCSR_MASK              (1ULL << XSTATE_BNDCSR_BIT)
#define XSTATE_OPMASK_MASK              (1ULL << XSTATE_OPMASK_BIT)
#define XSTATE_ZMM_Hi256_MASK           (1ULL << XSTATE_ZMM_Hi256_BIT)
#define XSTATE_Hi16_ZMM_MASK            (1ULL << XSTATE_Hi16_ZMM_BIT)
#define XSTATE_PKRU_MASK                (1ULL << XSTATE_PKRU_BIT)
#define XSTATE_XTILE_CFG_MASK           (1ULL << XSTATE_XTILE_CFG_BIT)
#define XSTATE_XTILE_DATA_MASK          (1ULL << XSTATE_XTILE_DATA_BIT)
#define XSTATE_APX_MASK                 (1ULL << XSTATE_APX_BIT)

/* CPUID feature words */
typedef enum FeatureWord {
    FEAT_1_EDX,         /* CPUID[1].EDX */
    FEAT_1_ECX,         /* CPUID[1].ECX */
    FEAT_7_0_EBX,       /* CPUID[EAX=7,ECX=0].EBX */
    FEAT_7_0_ECX,       /* CPUID[EAX=7,ECX=0].ECX */
    FEAT_7_0_EDX,       /* CPUID[EAX=7,ECX=0].EDX */
    FEAT_7_1_EAX,       /* CPUID[EAX=7,ECX=1].EAX */
    FEAT_7_1_ECX,       /* CPUID[EAX=7,ECX=1].ECX */
    FEAT_7_1_EDX,       /* CPUID[EAX=7,ECX=1].EDX */
    FEAT_29_0_EBX,      /* CPUID[EAX=0x29,ECX=0].EBX */
    FEAT_8000_0001_EDX, /* CPUID[8000_0001].EDX */
    FEAT_8000_0001_ECX, /* CPUID[8000_0001].ECX */
    FEAT_8000_0007_EDX, /* CPUID[8000_0007].EDX */
    FEAT_8000_0008_EBX, /* CPUID[8000_0008].EBX */
    FEAT_C000_0001_EDX, /* CPUID[C000_0001].EDX */
    FEAT_KVM,           /* CPUID[4000_0001].EAX (KVM_CPUID_FEATURES) */
    FEAT_KVM_HINTS,     /* CPUID[4000_0001].EDX */
    FEAT_HYPERV_EAX,    /* CPUID[4000_0003].EAX */
    FEAT_HYPERV_EBX,    /* CPUID[4000_0003].EBX */
    FEAT_HYPERV_EDX,    /* CPUID[4000_0003].EDX */
    FEAT_HV_RECOMM_EAX, /* CPUID[4000_0004].EAX */
    FEAT_HV_NESTED_EAX, /* CPUID[4000_000A].EAX */
    FEAT_SVM,           /* CPUID[8000_000A].EDX */
    FEAT_XSAVE,         /* CPUID[EAX=0xd,ECX=1].EAX */
    FEAT_6_EAX,         /* CPUID[6].EAX */
    FEAT_XSAVE_COMP_LO, /* CPUID[EAX=0xd,ECX=0].EAX */
    FEAT_XSAVE_COMP_HI, /* CPUID[EAX=0xd,ECX=0].EDX */
    FEAT_ARCH_CAPABILITIES,
    FEAT_CORE_CAPABILITY,
    FEAT_VMX_PROCBASED_CTLS,
    FEAT_VMX_SECONDARY_CTLS,
    FEAT_VMX_PINBASED_CTLS,
    FEAT_VMX_EXIT_CTLS,
    FEAT_VMX_ENTRY_CTLS,
    FEAT_VMX_MISC,
    FEAT_VMX_EPT_VPID_CAPS,
    FEAT_VMX_BASIC,
    FEAT_VMX_VMFUNC,
    FEAT_1E_1_EAX,      /* CPUID[EAX=0x1e,ECX=1].EAX */
    FEATURE_WORDS,
} FeatureWord;

typedef uint64_t FeatureWordArray[FEATURE_WORDS];

/* cpuid_features bits */
#define CPUID_FP87 (1U << 0)
#define CPUID_VME  (1U << 1)
#define CPUID_DE   (1U << 2)
#define CPUID_PSE  (1U << 3)
#define CPUID_TSC  (1U << 4)
#define CPUID_MSR  (1U << 5)
#define CPUID_PAE  (1U << 6)
#define CPUID_MCE  (1U << 7)
#define CPUID_CX8  (1U << 8)
#define CPUID_APIC (1U << 9)
#define CPUID_SEP  (1U << 11) /* sysenter/sysexit */
#define CPUID_MTRR (1U << 12)
#define CPUID_PGE  (1U << 13)
#define CPUID_MCA  (1U << 14)
#define CPUID_CMOV (1U << 15)
#define CPUID_PAT  (1U << 16)
#define CPUID_PSE36   (1U << 17)
#define CPUID_PN   (1U << 18)
#define CPUID_CLFLUSH (1U << 19)
#define CPUID_DTS (1U << 21)
#define CPUID_ACPI (1U << 22)
#define CPUID_MMX  (1U << 23)
#define CPUID_FXSR (1U << 24)
#define CPUID_SSE  (1U << 25)
#define CPUID_SSE2 (1U << 26)
#define CPUID_SS (1U << 27)
#define CPUID_HT (1U << 28)
#define CPUID_TM (1U << 29)
#define CPUID_IA64 (1U << 30)
#define CPUID_PBE (1U << 31)

#define CPUID_EXT_SSE3     (1U << 0)
#define CPUID_EXT_PCLMULQDQ (1U << 1)
#define CPUID_EXT_DTES64   (1U << 2)
#define CPUID_EXT_MONITOR  (1U << 3)
#define CPUID_EXT_DSCPL    (1U << 4)
#define CPUID_EXT_VMX      (1U << 5)
#define CPUID_EXT_SMX      (1U << 6)
#define CPUID_EXT_EST      (1U << 7)
#define CPUID_EXT_TM2      (1U << 8)
#define CPUID_EXT_SSSE3    (1U << 9)
#define CPUID_EXT_CID      (1U << 10)
#define CPUID_EXT_FMA      (1U << 12)
#define CPUID_EXT_CX16     (1U << 13)
#define CPUID_EXT_XTPR     (1U << 14)
#define CPUID_EXT_PDCM     (1U << 15)
#define CPUID_EXT_PCID     (1U << 17)
#define CPUID_EXT_DCA      (1U << 18)
#define CPUID_EXT_SSE41    (1U << 19)
#define CPUID_EXT_SSE42    (1U << 20)
#define CPUID_EXT_X2APIC   (1U << 21)
#define CPUID_EXT_MOVBE    (1U << 22)
#define CPUID_EXT_POPCNT   (1U << 23)
#define CPUID_EXT_TSC_DEADLINE_TIMER (1U << 24)
#define CPUID_EXT_AES      (1U << 25)
#define CPUID_EXT_XSAVE    (1U << 26)
#define CPUID_EXT_OSXSAVE  (1U << 27)
#define CPUID_EXT_AVX      (1U << 28)
#define CPUID_EXT_F16C     (1U << 29)
#define CPUID_EXT_RDRAND   (1U << 30)
#define CPUID_EXT_HYPERVISOR  (1U << 31)

#define CPUID_EXT2_FPU     (1U << 0)
#define CPUID_EXT2_VME     (1U << 1)
#define CPUID_EXT2_DE      (1U << 2)
#define CPUID_EXT2_PSE     (1U << 3)
#define CPUID_EXT2_TSC     (1U << 4)
#define CPUID_EXT2_MSR     (1U << 5)
#define CPUID_EXT2_PAE     (1U << 6)
#define CPUID_EXT2_MCE     (1U << 7)
#define CPUID_EXT2_CX8     (1U << 8)
#define CPUID_EXT2_APIC    (1U << 9)
#define CPUID_EXT2_SYSCALL (1U << 11)
#define CPUID_EXT2_MTRR    (1U << 12)
#define CPUID_EXT2_PGE     (1U << 13)
#define CPUID_EXT2_MCA     (1U << 14)
#define CPUID_EXT2_CMOV    (1U << 15)
#define CPUID_EXT2_PAT     (1U << 16)
#define CPUID_EXT2_PSE36   (1U << 17)
#define CPUID_EXT2_MP      (1U << 19)
#define CPUID_EXT2_NX      (1U << 20)
#define CPUID_EXT2_MMXEXT  (1U << 22)
#define CPUID_EXT2_MMX     (1U << 23)
#define CPUID_EXT2_FXSR    (1U << 24)
#define CPUID_EXT2_FFXSR   (1U << 25)
#define CPUID_EXT2_PDPE1GB (1U << 26)
#define CPUID_EXT2_RDTSCP  (1U << 27)
#define CPUID_EXT2_LM      (1U << 29)
#define CPUID_EXT2_3DNOWEXT (1U << 30)
#define CPUID_EXT2_3DNOW   (1U << 31)

/* CPUID[8000_0001].EDX bits that are aliase of CPUID[1].EDX bits on AMD CPUs */
#define CPUID_EXT2_AMD_ALIASES (CPUID_EXT2_FPU | CPUID_EXT2_VME | \
                                CPUID_EXT2_DE | CPUID_EXT2_PSE | \
                                CPUID_EXT2_TSC | CPUID_EXT2_MSR | \
                                CPUID_EXT2_PAE | CPUID_EXT2_MCE | \
                                CPUID_EXT2_CX8 | CPUID_EXT2_APIC | \
                                CPUID_EXT2_MTRR | CPUID_EXT2_PGE | \
                                CPUID_EXT2_MCA | CPUID_EXT2_CMOV | \
                                CPUID_EXT2_PAT | CPUID_EXT2_PSE36 | \
                                CPUID_EXT2_MMX | CPUID_EXT2_FXSR)

#define CPUID_EXT3_LAHF_LM (1U << 0)
#define CPUID_EXT3_CMP_LEG (1U << 1)
#define CPUID_EXT3_SVM     (1U << 2)
#define CPUID_EXT3_EXTAPIC (1U << 3)
#define CPUID_EXT3_CR8LEG  (1U << 4)
#define CPUID_EXT3_ABM     (1U << 5)
#define CPUID_EXT3_SSE4A   (1U << 6)
#define CPUID_EXT3_MISALIGNSSE (1U << 7)
#define CPUID_EXT3_3DNOWPREFETCH (1U << 8)
#define CPUID_EXT3_OSVW    (1U << 9)
#define CPUID_EXT3_IBS     (1U << 10)
#define CPUID_EXT3_XOP     (1U << 11)
#define CPUID_EXT3_SKINIT  (1U << 12)
#define CPUID_EXT3_WDT     (1U << 13)
#define CPUID_EXT3_LWP     (1U << 15)
#define CPUID_EXT3_FMA4    (1U << 16)
#define CPUID_EXT3_TCE     (1U << 17)
#define CPUID_EXT3_NODEID  (1U << 19)
#define CPUID_EXT3_TBM     (1U << 21)
#define CPUID_EXT3_TOPOEXT (1U << 22)
#define CPUID_EXT3_PERFCORE (1U << 23)
#define CPUID_EXT3_PERFNB  (1U << 24)

#define CPUID_SVM_NPT          (1U << 0)
#define CPUID_SVM_LBRV         (1U << 1)
#define CPUID_SVM_SVMLOCK      (1U << 2)
#define CPUID_SVM_NRIPSAVE     (1U << 3)
#define CPUID_SVM_TSCSCALE     (1U << 4)
#define CPUID_SVM_VMCBCLEAN    (1U << 5)
#define CPUID_SVM_FLUSHASID    (1U << 6)
#define CPUID_SVM_DECODEASSIST (1U << 7)
#define CPUID_SVM_PAUSEFILTER  (1U << 10)
#define CPUID_SVM_PFTHRESHOLD  (1U << 12)

/* Support RDFSBASE/RDGSBASE/WRFSBASE/WRGSBASE */
#define CPUID_7_0_EBX_FSGSBASE          (1U << 0)
/* 1st Group of Advanced Bit Manipulation Extensions */
#define CPUID_7_0_EBX_BMI1              (1U << 3)
/* Hardware Lock Elision */
#define CPUID_7_0_EBX_HLE               (1U << 4)
/* Intel Advanced Vector Extensions 2 */
#define CPUID_7_0_EBX_AVX2              (1U << 5)
/* Supervisor-mode Execution Prevention */
/* The x87 data pointer changes only on an unmasked x87 exception */
#define CPUID_7_0_EBX_FDP_EXCPTN_ONLY   (1U << 6)
#define CPUID_7_0_EBX_SMEP              (1U << 7)
/* 2nd Group of Advanced Bit Manipulation Extensions */
#define CPUID_7_0_EBX_BMI2              (1U << 8)
/* Enhanced REP MOVSB/STOSB */
#define CPUID_7_0_EBX_ERMS              (1U << 9)
/* Invalidate Process-Context Identifier */
#define CPUID_7_0_EBX_INVPCID           (1U << 10)
/* Restricted Transactional Memory */
#define CPUID_7_0_EBX_RTM               (1U << 11)
/* Memory Protection Extension */
/* FCS and FDS are deprecated: the processor saves them as zero */
#define CPUID_7_0_EBX_ZERO_FCS_FDS      (1U << 13)
#define CPUID_7_0_EBX_MPX               (1U << 14)
/* AVX-512 Foundation */
#define CPUID_7_0_EBX_AVX512F           (1U << 16)
/* AVX-512 Doubleword & Quadword Instruction */
#define CPUID_7_0_EBX_AVX512DQ          (1U << 17)
/* Read Random SEED */
#define CPUID_7_0_EBX_RDSEED            (1U << 18)
/* ADCX and ADOX instructions */
#define CPUID_7_0_EBX_ADX               (1U << 19)
/* Supervisor Mode Access Prevention */
#define CPUID_7_0_EBX_SMAP              (1U << 20)
/* AVX-512 Integer Fused Multiply Add */
#define CPUID_7_0_EBX_AVX512IFMA        (1U << 21)
/* Persistent Commit */
#define CPUID_7_0_EBX_PCOMMIT           (1U << 22)
/* Flush a Cache Line Optimized */
#define CPUID_7_0_EBX_CLFLUSHOPT        (1U << 23)
/* Cache Line Write Back */
#define CPUID_7_0_EBX_CLWB              (1U << 24)
/* Intel Processor Trace */
#define CPUID_7_0_EBX_INTEL_PT          (1U << 25)
/* AVX-512 Prefetch */
#define CPUID_7_0_EBX_AVX512PF          (1U << 26)
/* AVX-512 Exponential and Reciprocal */
#define CPUID_7_0_EBX_AVX512ER          (1U << 27)
/* AVX-512 Conflict Detection */
#define CPUID_7_0_EBX_AVX512CD          (1U << 28)
/* SHA1/SHA256 Instruction Extensions */
#define CPUID_7_0_EBX_SHA_NI            (1U << 29)
/* AVX-512 Byte and Word Instructions */
#define CPUID_7_0_EBX_AVX512BW          (1U << 30)
/* AVX-512 Vector Length Extensions */
#define CPUID_7_0_EBX_AVX512VL          (1U << 31)

/* AVX-512 Vector Byte Manipulation Instruction */
#define CPUID_7_0_ECX_AVX512_VBMI       (1U << 1)
/* User-Mode Instruction Prevention */
#define CPUID_7_0_ECX_UMIP              (1U << 2)
/* Protection Keys for User-mode Pages */
#define CPUID_7_0_ECX_PKU               (1U << 3)
/* OS Enable Protection Keys */
#define CPUID_7_0_ECX_OSPKE             (1U << 4)
/* UMONITOR/UMWAIT/TPAUSE Instructions */
#define CPUID_7_0_ECX_WAITPKG           (1U << 5)
/* Additional AVX-512 Vector Byte Manipulation Instruction */
#define CPUID_7_0_ECX_AVX512_VBMI2      (1U << 6)
/* Galois Field New Instructions */
#define CPUID_7_0_ECX_GFNI              (1U << 8)
/* Vector AES Instructions */
#define CPUID_7_0_ECX_VAES              (1U << 9)
/* Carry-Less Multiplication Quadword */
#define CPUID_7_0_ECX_VPCLMULQDQ        (1U << 10)
/* Vector Neural Network Instructions */
#define CPUID_7_0_ECX_AVX512VNNI        (1U << 11)
/* Support for VPOPCNT[B,W] and VPSHUFBITQMB */
#define CPUID_7_0_ECX_AVX512BITALG      (1U << 12)
/* POPCNT for vectors of DW/QW */
#define CPUID_7_0_ECX_AVX512_VPOPCNTDQ  (1U << 14)
/* 5-level Page Tables */
#define CPUID_7_0_ECX_LA57              (1U << 16)
/* Read Processor ID */
#define CPUID_7_0_ECX_RDPID             (1U << 22)
/* Cache Line Demote Instruction */
#define CPUID_7_0_ECX_CLDEMOTE          (1U << 25)
/* Move Doubleword as Direct Store Instruction */
#define CPUID_7_0_ECX_MOVDIRI           (1U << 27)
/* Move 64 Bytes as Direct Store Instruction */
#define CPUID_7_0_ECX_MOVDIR64B         (1U << 28)
/* Enqueue Stores */
#define CPUID_7_0_ECX_ENQCMD            (1U << 29)

/* AVX512 Neural Network Instructions */
#define CPUID_7_0_EDX_AVX512_4VNNIW     (1U << 2)
/* AVX512 Multiply Accumulation Single Precision */
#define CPUID_7_0_EDX_AVX512_4FMAPS     (1U << 3)
/* Advanced Matrix Extensions BFloat16 */
#define CPUID_7_0_EDX_AMX_BF16          (1U << 22)
/* Advanced Matrix Extensions Tile */
#define CPUID_7_0_EDX_AMX_TILE          (1U << 24)
/* Advanced Matrix Extensions INT8 */
#define CPUID_7_0_EDX_AMX_INT8          (1U << 25)
/* Speculation Control */
#define CPUID_7_0_EDX_SPEC_CTRL         (1U << 26)
/* Single Thread Indirect Branch Predictors */
#define CPUID_7_0_EDX_STIBP             (1U << 27)
/* Arch Capabilities */
#define CPUID_7_0_EDX_ARCH_CAPABILITIES (1U << 29)
/* Core Capability */
#define CPUID_7_0_EDX_CORE_CAPABILITY   (1U << 30)
/* Speculative Store Bypass Disable */
#define CPUID_7_0_EDX_SPEC_CTRL_SSBD    (1U << 31)

/* Restricted Transactional Memory Atomic Operations */
#define CPUID_7_1_EAX_RAO_INT           (1U << 3)
/* AVX512 BFloat16 Instruction */
/* AVX-VNNI: the VEX forms of VPDPBUSD, VPDPBUSDS, VPDPWSSD and VPDPWSSDS */
#define CPUID_7_1_EAX_AVX_VNNI          (1U << 4)
#define CPUID_7_1_EAX_AVX512_BF16       (1U << 5)
/* Compare and Add if Condition is Met */
#define CPUID_7_1_EAX_CMPCCXADD         (1U << 7)
/* Advanced Matrix Extensions FP16 */
#define CPUID_7_1_EAX_AMX_FP16          (1U << 21)
/* Move with Restricted Speculation */
#define CPUID_7_1_EAX_MOVRS             (1U << 31)

/* Immediate-form RDMSR and WRMSRNS */
#define CPUID_7_1_ECX_MSR_IMM           (1U << 5)

/* Advanced Matrix Extensions COMPLEX */
#define CPUID_7_1_EDX_AMX_COMPLEX        (1U << 8)
/* User-mode MSR access (requires IA32_USER_MSR_CTL and its bitmap). */
#define CPUID_7_1_EDX_USER_MSR          (1U << 15)
/* Advanced Performance Extensions */
#define CPUID_7_1_EDX_APX_F              (1U << 21)
#define CPUID_29_0_EBX_NCI_NDD_NF        (1U << 0)

/* CPUID[0x1e,1].EAX AMX feature aliases and extensions. */
#define CPUID_1E_1_EAX_AMX_INT8_ALIAS    (1U << 0)
#define CPUID_1E_1_EAX_AMX_BF16_ALIAS    (1U << 1)
#define CPUID_1E_1_EAX_AMX_COMPLEX_ALIAS (1U << 2)
#define CPUID_1E_1_EAX_AMX_FP16_ALIAS    (1U << 3)
#define CPUID_1E_1_EAX_AMX_FP8           (1U << 4)
/* Bit 6 is reserved. */
#define CPUID_1E_1_EAX_AMX_AVX512        (1U << 7)
#define CPUID_1E_1_EAX_AMX_MOVRS         (1U << 8)

/* CLZERO instruction */
#define CPUID_8000_0008_EBX_CLZERO      (1U << 0)
/* Always save/restore FP error pointers */
#define CPUID_8000_0008_EBX_XSAVEERPTR  (1U << 2)
/* Write back and do not invalidate cache */
#define CPUID_8000_0008_EBX_WBNOINVD    (1U << 9)
/* Indirect Branch Prediction Barrier */
#define CPUID_8000_0008_EBX_IBPB        (1U << 12)
/* Single Thread Indirect Branch Predictors */
#define CPUID_8000_0008_EBX_STIBP       (1U << 15)

#define CPUID_XSAVE_XSAVEOPT   (1U << 0)
#define CPUID_XSAVE_XSAVEC     (1U << 1)
#define CPUID_XSAVE_XGETBV1    (1U << 2)
#define CPUID_XSAVE_XSAVES     (1U << 3)

#define CPUID_6_EAX_ARAT       (1U << 2)

/* CPUID[0x80000007].EDX flags: */
#define CPUID_APM_INVTSC       (1U << 8)

#define CPUID_VENDOR_SZ      12

#define CPUID_VENDOR_INTEL_1 0x756e6547 /* "Genu" */
#define CPUID_VENDOR_INTEL_2 0x49656e69 /* "ineI" */
#define CPUID_VENDOR_INTEL_3 0x6c65746e /* "ntel" */
#define CPUID_VENDOR_INTEL "GenuineIntel"

#define CPUID_VENDOR_AMD_1   0x68747541 /* "Auth" */
#define CPUID_VENDOR_AMD_2   0x69746e65 /* "enti" */
#define CPUID_VENDOR_AMD_3   0x444d4163 /* "cAMD" */
#define CPUID_VENDOR_AMD   "AuthenticAMD"

#define CPUID_VENDOR_VIA   "CentaurHauls"

#define CPUID_VENDOR_HYGON    "HygonGenuine"

#define IS_INTEL_CPU(env) ((env)->cpuid_vendor1 == CPUID_VENDOR_INTEL_1 && \
                           (env)->cpuid_vendor2 == CPUID_VENDOR_INTEL_2 && \
                           (env)->cpuid_vendor3 == CPUID_VENDOR_INTEL_3)
#define IS_AMD_CPU(env) ((env)->cpuid_vendor1 == CPUID_VENDOR_AMD_1 && \
                         (env)->cpuid_vendor2 == CPUID_VENDOR_AMD_2 && \
                         (env)->cpuid_vendor3 == CPUID_VENDOR_AMD_3)

#define CPUID_MWAIT_IBE     (1U << 1) /* Interrupts can exit capability */
#define CPUID_MWAIT_EMX     (1U << 0) /* enumeration supported */

/* CPUID[0xB].ECX level types */
#define CPUID_TOPOLOGY_LEVEL_INVALID  (0U << 8)
#define CPUID_TOPOLOGY_LEVEL_SMT      (1U << 8)
#define CPUID_TOPOLOGY_LEVEL_CORE     (2U << 8)
#define CPUID_TOPOLOGY_LEVEL_DIE      (5U << 8)

/* MSR Feature Bits */
#define MSR_ARCH_CAP_RDCL_NO            (1U << 0)
#define MSR_ARCH_CAP_IBRS_ALL           (1U << 1)
#define MSR_ARCH_CAP_RSBA               (1U << 2)
#define MSR_ARCH_CAP_SKIP_L1DFL_VMENTRY (1U << 3)
#define MSR_ARCH_CAP_SSB_NO             (1U << 4)
#define MSR_ARCH_CAP_MDS_NO             (1U << 5)
#define MSR_ARCH_CAP_PSCHANGE_MC_NO     (1U << 6)
#define MSR_ARCH_CAP_TSX_CTRL_MSR       (1U << 7)
#define MSR_ARCH_CAP_TAA_NO             (1U << 8)

#define MSR_CORE_CAP_SPLIT_LOCK_DETECT  (1U << 5)

/* VMX MSR features */
#define MSR_VMX_BASIC_VMCS_REVISION_MASK             0x7FFFFFFFull
#define MSR_VMX_BASIC_VMXON_REGION_SIZE_MASK         (0x00001FFFull << 32)
#define MSR_VMX_BASIC_VMCS_MEM_TYPE_MASK             (0x003C0000ull << 32)
#define MSR_VMX_BASIC_DUAL_MONITOR                   (1ULL << 49)
#define MSR_VMX_BASIC_INS_OUTS                       (1ULL << 54)
#define MSR_VMX_BASIC_TRUE_CTLS                      (1ULL << 55)

#define MSR_VMX_MISC_PREEMPTION_TIMER_SHIFT_MASK     0x1Full
#define MSR_VMX_MISC_STORE_LMA                       (1ULL << 5)
#define MSR_VMX_MISC_ACTIVITY_HLT                    (1ULL << 6)
#define MSR_VMX_MISC_ACTIVITY_SHUTDOWN               (1ULL << 7)
#define MSR_VMX_MISC_ACTIVITY_WAIT_SIPI              (1ULL << 8)
#define MSR_VMX_MISC_MAX_MSR_LIST_SIZE_MASK          0x0E000000ull
#define MSR_VMX_MISC_VMWRITE_VMEXIT                  (1ULL << 29)
#define MSR_VMX_MISC_ZERO_LEN_INJECT                 (1ULL << 30)

#define MSR_VMX_EPT_EXECONLY                         (1ULL << 0)
#define MSR_VMX_EPT_PAGE_WALK_LENGTH_4               (1ULL << 6)
#define MSR_VMX_EPT_PAGE_WALK_LENGTH_5               (1ULL << 7)
#define MSR_VMX_EPT_UC                               (1ULL << 8)
#define MSR_VMX_EPT_WB                               (1ULL << 14)
#define MSR_VMX_EPT_2MB                              (1ULL << 16)
#define MSR_VMX_EPT_1GB                              (1ULL << 17)
#define MSR_VMX_EPT_INVEPT                           (1ULL << 20)
#define MSR_VMX_EPT_AD_BITS                          (1ULL << 21)
#define MSR_VMX_EPT_ADVANCED_VMEXIT_INFO             (1ULL << 22)
#define MSR_VMX_EPT_INVEPT_SINGLE_CONTEXT            (1ULL << 25)
#define MSR_VMX_EPT_INVEPT_ALL_CONTEXT               (1ULL << 26)
#define MSR_VMX_EPT_INVVPID                          (1ULL << 32)
#define MSR_VMX_EPT_INVVPID_SINGLE_ADDR              (1ULL << 40)
#define MSR_VMX_EPT_INVVPID_SINGLE_CONTEXT           (1ULL << 41)
#define MSR_VMX_EPT_INVVPID_ALL_CONTEXT              (1ULL << 42)
#define MSR_VMX_EPT_INVVPID_SINGLE_CONTEXT_NOGLOBALS (1ULL << 43)

#define MSR_VMX_VMFUNC_EPT_SWITCHING                 (1ULL << 0)


/* VMX controls */
#define VMX_CPU_BASED_VIRTUAL_INTR_PENDING          0x00000004
#define VMX_CPU_BASED_USE_TSC_OFFSETING             0x00000008
#define VMX_CPU_BASED_HLT_EXITING                   0x00000080
#define VMX_CPU_BASED_INVLPG_EXITING                0x00000200
#define VMX_CPU_BASED_MWAIT_EXITING                 0x00000400
#define VMX_CPU_BASED_RDPMC_EXITING                 0x00000800
#define VMX_CPU_BASED_RDTSC_EXITING                 0x00001000
#define VMX_CPU_BASED_CR3_LOAD_EXITING              0x00008000
#define VMX_CPU_BASED_CR3_STORE_EXITING             0x00010000
#define VMX_CPU_BASED_CR8_LOAD_EXITING              0x00080000
#define VMX_CPU_BASED_CR8_STORE_EXITING             0x00100000
#define VMX_CPU_BASED_TPR_SHADOW                    0x00200000
#define VMX_CPU_BASED_VIRTUAL_NMI_PENDING           0x00400000
#define VMX_CPU_BASED_MOV_DR_EXITING                0x00800000
#define VMX_CPU_BASED_UNCOND_IO_EXITING             0x01000000
#define VMX_CPU_BASED_USE_IO_BITMAPS                0x02000000
#define VMX_CPU_BASED_MONITOR_TRAP_FLAG             0x08000000
#define VMX_CPU_BASED_USE_MSR_BITMAPS               0x10000000
#define VMX_CPU_BASED_MONITOR_EXITING               0x20000000
#define VMX_CPU_BASED_PAUSE_EXITING                 0x40000000
#define VMX_CPU_BASED_ACTIVATE_SECONDARY_CONTROLS   0x80000000

#define VMX_SECONDARY_EXEC_VIRTUALIZE_APIC_ACCESSES 0x00000001
#define VMX_SECONDARY_EXEC_ENABLE_EPT               0x00000002
#define VMX_SECONDARY_EXEC_DESC                     0x00000004
#define VMX_SECONDARY_EXEC_RDTSCP                   0x00000008
#define VMX_SECONDARY_EXEC_VIRTUALIZE_X2APIC_MODE   0x00000010
#define VMX_SECONDARY_EXEC_ENABLE_VPID              0x00000020
#define VMX_SECONDARY_EXEC_WBINVD_EXITING           0x00000040
#define VMX_SECONDARY_EXEC_UNRESTRICTED_GUEST       0x00000080
#define VMX_SECONDARY_EXEC_APIC_REGISTER_VIRT       0x00000100
#define VMX_SECONDARY_EXEC_VIRTUAL_INTR_DELIVERY    0x00000200
#define VMX_SECONDARY_EXEC_PAUSE_LOOP_EXITING       0x00000400
#define VMX_SECONDARY_EXEC_RDRAND_EXITING           0x00000800
#define VMX_SECONDARY_EXEC_ENABLE_INVPCID           0x00001000
#define VMX_SECONDARY_EXEC_ENABLE_VMFUNC            0x00002000
#define VMX_SECONDARY_EXEC_SHADOW_VMCS              0x00004000
#define VMX_SECONDARY_EXEC_ENCLS_EXITING            0x00008000
#define VMX_SECONDARY_EXEC_RDSEED_EXITING           0x00010000
#define VMX_SECONDARY_EXEC_ENABLE_PML               0x00020000
#define VMX_SECONDARY_EXEC_XSAVES                   0x00100000

#define VMX_PIN_BASED_EXT_INTR_MASK                 0x00000001
#define VMX_PIN_BASED_NMI_EXITING                   0x00000008
#define VMX_PIN_BASED_VIRTUAL_NMIS                  0x00000020
#define VMX_PIN_BASED_VMX_PREEMPTION_TIMER          0x00000040
#define VMX_PIN_BASED_POSTED_INTR                   0x00000080

#define VMX_VM_EXIT_SAVE_DEBUG_CONTROLS             0x00000004
#define VMX_VM_EXIT_HOST_ADDR_SPACE_SIZE            0x00000200
#define VMX_VM_EXIT_LOAD_IA32_PERF_GLOBAL_CTRL      0x00001000
#define VMX_VM_EXIT_ACK_INTR_ON_EXIT                0x00008000
#define VMX_VM_EXIT_SAVE_IA32_PAT                   0x00040000
#define VMX_VM_EXIT_LOAD_IA32_PAT                   0x00080000
#define VMX_VM_EXIT_SAVE_IA32_EFER                  0x00100000
#define VMX_VM_EXIT_LOAD_IA32_EFER                  0x00200000
#define VMX_VM_EXIT_SAVE_VMX_PREEMPTION_TIMER       0x00400000
#define VMX_VM_EXIT_CLEAR_BNDCFGS                   0x00800000
#define VMX_VM_EXIT_PT_CONCEAL_PIP                  0x01000000
#define VMX_VM_EXIT_CLEAR_IA32_RTIT_CTL             0x02000000

#define VMX_VM_ENTRY_LOAD_DEBUG_CONTROLS            0x00000004
#define VMX_VM_ENTRY_IA32E_MODE                     0x00000200
#define VMX_VM_ENTRY_SMM                            0x00000400
#define VMX_VM_ENTRY_DEACT_DUAL_MONITOR             0x00000800
#define VMX_VM_ENTRY_LOAD_IA32_PERF_GLOBAL_CTRL     0x00002000
#define VMX_VM_ENTRY_LOAD_IA32_PAT                  0x00004000
#define VMX_VM_ENTRY_LOAD_IA32_EFER                 0x00008000
#define VMX_VM_ENTRY_LOAD_BNDCFGS                   0x00010000
#define VMX_VM_ENTRY_PT_CONCEAL_PIP                 0x00020000
#define VMX_VM_ENTRY_LOAD_IA32_RTIT_CTL             0x00040000

/* Supported Hyper-V Enlightenments */
#define HYPERV_FEAT_RELAXED             0
#define HYPERV_FEAT_VAPIC               1
#define HYPERV_FEAT_TIME                2
#define HYPERV_FEAT_CRASH               3
#define HYPERV_FEAT_RESET               4
#define HYPERV_FEAT_VPINDEX             5
#define HYPERV_FEAT_RUNTIME             6
#define HYPERV_FEAT_SYNIC               7
#define HYPERV_FEAT_STIMER              8
#define HYPERV_FEAT_FREQUENCIES         9
#define HYPERV_FEAT_REENLIGHTENMENT     10
#define HYPERV_FEAT_TLBFLUSH            11
#define HYPERV_FEAT_EVMCS               12
#define HYPERV_FEAT_IPI                 13
#define HYPERV_FEAT_STIMER_DIRECT       14

#ifndef HYPERV_SPINLOCK_NEVER_RETRY
#define HYPERV_SPINLOCK_NEVER_RETRY             0xFFFFFFFF
#endif

#define EXCP00_DIVZ	0
#define EXCP01_DB	1
#define EXCP02_NMI	2
#define EXCP03_INT3	3
#define EXCP04_INTO	4
#define EXCP05_BOUND	5
#define EXCP06_ILLOP	6
#define EXCP07_PREX	7
#define EXCP08_DBLE	8
#define EXCP09_XERR	9
#define EXCP0A_TSS	10
#define EXCP0B_NOSEG	11
#define EXCP0C_STACK	12
#define EXCP0D_GPF	13
#define EXCP0E_PAGE	14
#define EXCP10_COPR	16
#define EXCP11_ALGN	17
#define EXCP12_MCHK	18
#define EXCP13_XM	19

#define EXCP_VMEXIT     0x100 /* only for system emulation */
#define EXCP_SYSCALL    0x101 /* only for user emulation */
#define EXCP_VSYSCALL   0x102 /* only for user emulation */

/* i386-specific interrupt pending bits.  */
#define CPU_INTERRUPT_POLL      CPU_INTERRUPT_TGT_EXT_1
#define CPU_INTERRUPT_SMI       CPU_INTERRUPT_TGT_EXT_2
#define CPU_INTERRUPT_NMI       CPU_INTERRUPT_TGT_EXT_3
#define CPU_INTERRUPT_MCE       CPU_INTERRUPT_TGT_EXT_4
#define CPU_INTERRUPT_VIRQ      CPU_INTERRUPT_TGT_INT_0
#define CPU_INTERRUPT_SIPI      CPU_INTERRUPT_TGT_INT_1
#define CPU_INTERRUPT_TPR       CPU_INTERRUPT_TGT_INT_2

/* Use a clearer name for this.  */
#define CPU_INTERRUPT_INIT      CPU_INTERRUPT_RESET

/* Instead of computing the condition codes after each x86 instruction,
 * QEMU just stores one operand (called CC_SRC), the result
 * (called CC_DST) and the type of operation (called CC_OP). When the
 * condition codes are needed, the condition codes can be calculated
 * using this information. Condition codes are not generated if they
 * are only needed for conditional branches.
 */
typedef enum {
    CC_OP_DYNAMIC, /* must use dynamic code to get cc_op */
    CC_OP_EFLAGS,  /* all cc are explicitly computed, CC_SRC = flags */

    CC_OP_MULB, /* modify all flags, C, O = (CC_SRC != 0) */
    CC_OP_MULW,
    CC_OP_MULL,
    CC_OP_MULQ,

    CC_OP_ADDB, /* modify all flags, CC_DST = res, CC_SRC = src1 */
    CC_OP_ADDW,
    CC_OP_ADDL,
    CC_OP_ADDQ,

    CC_OP_ADCB, /* modify all flags, CC_DST = res, CC_SRC = src1 */
    CC_OP_ADCW,
    CC_OP_ADCL,
    CC_OP_ADCQ,

    CC_OP_SUBB, /* modify all flags, CC_DST = res, CC_SRC = src1 */
    CC_OP_SUBW,
    CC_OP_SUBL,
    CC_OP_SUBQ,

    CC_OP_SBBB, /* modify all flags, CC_DST = res, CC_SRC = src1 */
    CC_OP_SBBW,
    CC_OP_SBBL,
    CC_OP_SBBQ,

    CC_OP_LOGICB, /* modify all flags, CC_DST = res */
    CC_OP_LOGICW,
    CC_OP_LOGICL,
    CC_OP_LOGICQ,

    CC_OP_INCB, /* modify all flags except, CC_DST = res, CC_SRC = C */
    CC_OP_INCW,
    CC_OP_INCL,
    CC_OP_INCQ,

    CC_OP_DECB, /* modify all flags except, CC_DST = res, CC_SRC = C  */
    CC_OP_DECW,
    CC_OP_DECL,
    CC_OP_DECQ,

    CC_OP_SHLB, /* modify all flags, CC_DST = res, CC_SRC.msb = C */
    CC_OP_SHLW,
    CC_OP_SHLL,
    CC_OP_SHLQ,

    CC_OP_SARB, /* modify all flags, CC_DST = res, CC_SRC.lsb = C */
    CC_OP_SARW,
    CC_OP_SARL,
    CC_OP_SARQ,

    CC_OP_BMILGB, /* Z,S via CC_DST, C = SRC==0; O=0; P,A undefined */
    CC_OP_BMILGW,
    CC_OP_BMILGL,
    CC_OP_BMILGQ,

    CC_OP_ADCX, /* CC_DST = C, CC_SRC = rest.  */
    CC_OP_ADOX, /* CC_DST = O, CC_SRC = rest.  */
    CC_OP_ADCOX, /* CC_DST = C, CC_SRC2 = O, CC_SRC = rest.  */

    CC_OP_CLR, /* Z set, all other flags clear.  */
    CC_OP_POPCNT, /* Z via CC_SRC, all other flags clear.  */

    /* A comparison: the flags of CC_DST - CC_SRC, which nobody has worked
     * out. Like those of the operations above, the sizes of this and the
     * next lie four apart from CC_OP_ADDB. */
    CC_OP_CMPB = CC_OP_ADDB + 48,
    CC_OP_CMPW,
    CC_OP_CMPL,
    CC_OP_CMPQ,

    CC_OP_IMULB, /* CC_DST = res; C, O = (it is not CC_SRC * CC_SRC2,
                    all three as numbers with a sign) */
    CC_OP_IMULW,
    CC_OP_IMULL,
    CC_OP_IMULQ,

    /* Set in one of CC_OP_MULB to CC_OP_SARQ, apart from the ADC and SBB
     * ones, or in a comparison: the flags of that operation, but C is the
     * lowest bit of CC_SRC2. For an instruction that sets C and leaves the
     * other flags as they were, such as a bit test, behind an operation
     * whose flags are still to be worked out. */
    CC_OP_CARRY = 0x40,

    /* The same for a rotation, which sets C and O: C is the second bit of
     * CC_SRC2, and O is set if that is not the same as the lowest one. This
     * one can also be set in CC_OP_EFLAGS. */
    CC_OP_ROTATE = 0x80,

    CC_OP_NB = CC_OP_ROTATE + CC_OP_CMPQ + 1,

    /* Known to the translator only, set in one of CC_OP_INCB to CC_OP_DECQ:
     * that operation behind flags of which it knows no more than that the
     * CPU state says what they are. They stay where they are, for C is still
     * theirs. The other flags are those of CC_INC, the result. The CPU state
     * has the operation above theirs: see X86_CC_OP_INC_SHIFT. */
    CC_OP_KEEPS_C = 0x100,
} CCOp;

/* cc_op of the CPU state is one of these, and may have a CC_OP_INCB to
 * CC_OP_DECQ in its second byte. */
#define X86_CC_OP_MASK 0xff
#define X86_CC_OP_INC_SHIFT 8

typedef struct SegmentCache {
    uint32_t selector;
    target_ulong base;
    uint32_t limit;
    uint32_t flags;
} SegmentCache;

/*
 * The offsets a segment lets an access use, worked out when the register is
 * loaded so that translated code checks an access with one comparison: n
 * bytes at offset o are allowed when (o - lo) + (n - 1) <= span, in 64-bit
 * arithmetic, with o - lo taken modulo X86_SEG_OFFSET_MASK + 1: an offset
 * below lo then lies above every span and stays there when the size is
 * added. A segment that allows nothing has a lo no 32-bit offset reaches
 * and a span of 0. The structure keeps -lo, which translated code adds: a
 * subtraction there would show up in the hooks on guest subtractions.
 *
 * A register has three of these. Protected mode goes by the descriptor: a
 * read needs a data segment or a readable code segment, a write a writable
 * data segment, an expand-down segment allows the offsets above its limit,
 * and a register that holds no segment allows nothing. Real mode and
 * virtual-8086 mode go by the limit alone.
 */
typedef struct X86SegBounds {
    uint64_t bias; /* -lo */
    uint32_t span;
    /* For an access of 2, 4 or 8 bytes: how many offsets from lo on it may
     * start at, which is all translated code has to compare with. An access
     * of one byte compares with the span. */
    uint32_t starts[3];
} X86SegBounds;

#define X86_SEG_OFFSET_MASK ((1ULL << 34) - 1)

/* Whether the bounds allow size bytes at a 32-bit offset. */
static inline bool x86_seg_bounds_allow(const X86SegBounds *bounds,
                                        uint32_t offset, unsigned size)
{
    return ((offset + bounds->bias) & X86_SEG_OFFSET_MASK) + (size - 1) <=
           bounds->span;
}

enum {
    X86_SEG_READ,
    X86_SEG_WRITE,
    X86_SEG_REAL,
    X86_SEG_BOUNDS
};

/* Outside 64-bit code translated code sets this bit in the 32-bit linear
 * address of an access its segment does not allow. With bit 63 clear the
 * result is no canonical address, and the fault that follows from it is
 * #SS(0) or #GP(0). */
#define X86_SEG_FAULT_ADDR (1ULL << 62)

#define MMREG_UNION(n, bits)        \
    union n {                       \
        uint8_t  _b_##n[(bits)/8];  \
        uint16_t _w_##n[(bits)/16]; \
        uint32_t _l_##n[(bits)/32]; \
        uint64_t _q_##n[(bits)/64]; \
        float32  _s_##n[(bits)/32]; \
        float64  _d_##n[(bits)/64]; \
    }

typedef union {
    uint8_t _b[16];
    uint16_t _w[8];
    uint32_t _l[4];
    uint64_t _q[2];
    float32 _s[4];
    float64 _d[2];
} XMMReg;

typedef union {
    uint8_t _b[32];
    uint16_t _w[16];
    uint32_t _l[8];
    uint64_t _q[4];
    float32 _s[8];
    float64 _d[4];
} YMMReg;

#if 0
typedef union {
    uint8_t _b[64];
    uint16_t _w[32];
    uint32_t _l[16];
    uint64_t _q[8];
    float32 _s[16];
    float64 _d[8];
} ZMMReg;
#endif

typedef MMREG_UNION(ZMMReg, 512) ZMMReg;
typedef MMREG_UNION(MMXReg, 64)  MMXReg;

typedef struct BNDReg {
    uint64_t lb;
    uint64_t ub;
} BNDReg;

typedef struct BNDCSReg {
    uint64_t cfgu;
    uint64_t sts;
} BNDCSReg;

#define BNDCFG_ENABLE       1ULL
#define BNDCFG_BNDPRESERVE  2ULL
#define BNDCFG_BDIR_MASK    TARGET_PAGE_MASK

/* The translator moves consecutive qwords at increasing offsets and
 * addresses the low XMM and YMM lanes from the start of a ZMM register.
 * Only the elements within a host qword change order on big-endian hosts. */
#define ZMM_Q(n) _q_ZMMReg[n]
#define ZMM_D(n) _d_ZMMReg[n]
#ifdef HOST_WORDS_BIGENDIAN
#define ZMM_B(n) _b_ZMMReg[(n) ^ 7]
#define ZMM_W(n) _w_ZMMReg[(n) ^ 3]
#define ZMM_L(n) _l_ZMMReg[(n) ^ 1]
#define ZMM_S(n) _s_ZMMReg[(n) ^ 1]

#define MMX_B(n) _b_MMXReg[7 - (n)]
#define MMX_W(n) _w_MMXReg[3 - (n)]
#define MMX_L(n) _l_MMXReg[1 - (n)]
#define MMX_S(n) _s_MMXReg[1 - (n)]
#else
#define ZMM_B(n) _b_ZMMReg[n]
#define ZMM_W(n) _w_ZMMReg[n]
#define ZMM_L(n) _l_ZMMReg[n]
#define ZMM_S(n) _s_ZMMReg[n]

#define MMX_B(n) _b_MMXReg[n]
#define MMX_W(n) _w_MMXReg[n]
#define MMX_L(n) _l_MMXReg[n]
#define MMX_S(n) _s_MMXReg[n]
#endif
#define MMX_Q(n) _q_MMXReg[n]

typedef union {
    floatx80 QEMU_ALIGN(16, d);
    MMXReg mmx;
} FPReg;

typedef struct {
    uint64_t base;
    uint64_t mask;
} MTRRVar;

#define CPU_NB_REGS64 16
#define CPU_NB_REGS32 8

#ifdef TARGET_X86_64
#define CPU_NB_REGS CPU_NB_REGS64
#else
#define CPU_NB_REGS CPU_NB_REGS32
#endif

#define MAX_FIXED_COUNTERS 3
#define MAX_GP_COUNTERS    (MSR_IA32_PERF_STATUS - MSR_P6_EVNTSEL0)

#define TARGET_INSN_START_EXTRA_WORDS 1
/* The extra restore word records the CC operation, whether the memory
 * operand goes through SS, and whether there is an exit check before
 * the next instruction. */
#define X86_INSN_CC_OP_MASK 0xff
#define X86_INSN_STACK_OPERAND 0x100
#define X86_INSN_CHECK_AFTER 0x200

#define NB_OPMASK_REGS 8

/* Internal descriptor shared by AMX memory translators and helpers. */
#define AMX_MEM_TILE_MASK 0x7
#define AMX_MEM_STORE (1U << 3)
#define AMX_MEM_ADDR32 (1U << 4)
#define AMX_MEM_ADD_SEG (1U << 5)
#define AMX_MEM_SEG_SHIFT 6
#define AMX_MEM_SEG_MASK 0x7
#define AMX_MEM_SS (1U << 9)

/* Internal descriptor shared by AMX compute translators and helpers. */
#define AMX_COMPUTE_DST_SHIFT 0
#define AMX_COMPUTE_SRC1_SHIFT 3
#define AMX_COMPUTE_SRC2_SHIFT 6
#define AMX_COMPUTE_OP_SHIFT 9
#define AMX_COMPUTE_TILE_MASK 0x7
#define AMX_COMPUTE_OP_MASK 0xf

typedef enum AMXComputeOp {
    AMX_COMPUTE_TDPBSSD,
    AMX_COMPUTE_TDPBSUD,
    AMX_COMPUTE_TDPBUSD,
    AMX_COMPUTE_TDPBUUD,
    AMX_COMPUTE_TDPBF16PS,
    AMX_COMPUTE_TDPFP16PS,
    AMX_COMPUTE_TCMMIMFP16PS,
    AMX_COMPUTE_TCMMRLFP16PS,
    AMX_COMPUTE_TDPBF8PS,
    AMX_COMPUTE_TDPBHF8PS,
    AMX_COMPUTE_TDPHBF8PS,
    AMX_COMPUTE_TDPHF8PS,
    AMX_COMPUTE_COUNT,
} AMXComputeOp;

/* Internal descriptor shared by AMX-AVX512 tile-row translators/helpers. */
#define AMX_ROW_DST_SHIFT 0
#define AMX_ROW_DST_MASK 0x1f
#define AMX_ROW_SRC_SHIFT 5
#define AMX_ROW_SRC_MASK 0x7
#define AMX_ROW_OP_SHIFT 8
#define AMX_ROW_OP_MASK 0x7
#define AMX_ROW_IMMEDIATE (1U << 11)
#define AMX_ROW_SELECTOR_SHIFT 12
#define AMX_ROW_SELECTOR_MASK 0xff

typedef enum AMXTileRowOp {
    AMX_ROW_MOVE,
    AMX_ROW_D2PS,
    AMX_ROW_PS2BF16H,
    AMX_ROW_PS2BF16L,
    AMX_ROW_PS2PHH,
    AMX_ROW_PS2PHL,
    AMX_ROW_OP_COUNT,
} AMXTileRowOp;

/* Internal descriptor shared by the EVEX VMOVDQU translator and helpers. */
#define EVEX_VMOV_REG_SHIFT 0
#define EVEX_VMOV_REG_MASK  0x1f
#define EVEX_VMOV_SRC_SHIFT 5
#define EVEX_VMOV_ELEM_SHIFT 10
#define EVEX_VMOV_VL_SHIFT 12
#define EVEX_VMOV_MASK_SHIFT 14
#define EVEX_VMOV_ZERO (1U << 17)
#define EVEX_VMOV_ALIGNED (1U << 18)

/* Internal descriptor for register-only EVEX packed integer arithmetic. */
#define EVEX_PINT_DST_SHIFT 0
#define EVEX_PINT_REG_MASK  0x1f
#define EVEX_PINT_SRC1_SHIFT 5
#define EVEX_PINT_SRC2_SHIFT 10
#define EVEX_PINT_ELEM_SHIFT 15
#define EVEX_PINT_VL_SHIFT 17
#define EVEX_PINT_MASK_SHIFT 19
#define EVEX_PINT_ZERO (1U << 22)
#define EVEX_PINT_OP_SHIFT 23
#define EVEX_PINT_OP_MASK 0x3f

typedef enum EVEXPackedIntOp {
    EVEX_PINT_ADD,
    EVEX_PINT_SUB,
    EVEX_PINT_SAT_ADD_SIGNED,
    EVEX_PINT_SAT_ADD_UNSIGNED,
    EVEX_PINT_SAT_SUB_SIGNED,
    EVEX_PINT_SAT_SUB_UNSIGNED,
    EVEX_PINT_AVG_UNSIGNED,
    EVEX_PINT_AND,
    EVEX_PINT_AND_NOT,
    EVEX_PINT_OR,
    EVEX_PINT_XOR,
    EVEX_PINT_MIN_SIGNED,
    EVEX_PINT_MIN_UNSIGNED,
    EVEX_PINT_MAX_SIGNED,
    EVEX_PINT_MAX_UNSIGNED,
    EVEX_PINT_ABS,
    EVEX_PINT_LZCNT,
    EVEX_PINT_POPCNT,
    EVEX_PINT_MUL_LOW,
    EVEX_PINT_MUL_HIGH_SIGNED,
    EVEX_PINT_MUL_HIGH_UNSIGNED,
    EVEX_PINT_MUL_HRSW,
    EVEX_PINT_MUL_DQ_SIGNED,
    EVEX_PINT_MUL_DQ_UNSIGNED,
    EVEX_PINT_DOT_BYTE,
    EVEX_PINT_DOT_BYTE_SATURATE,
    EVEX_PINT_DOT_WORD,
    EVEX_PINT_DOT_WORD_SATURATE,
    EVEX_PINT_MADD52_LOW,
    EVEX_PINT_MADD52_HIGH,
    EVEX_PINT_PERMUTE,
    EVEX_PINT_PERMUTE_IN_LANE,
    EVEX_PINT_PERMUTE_TWO_INDEX,
    EVEX_PINT_PERMUTE_TWO_TABLE,
    EVEX_PINT_MULTISHIFT,
    EVEX_PINT_BLEND,
    EVEX_PINT_CONFLICT,
    EVEX_PINT_BROADCAST,
    EVEX_PINT_OP_COUNT,
} EVEXPackedIntOp;

/* Internal descriptor for register-only EVEX packed shifts and rotates. */
#define EVEX_SHIFT_DST_SHIFT 0
#define EVEX_SHIFT_REG_MASK 0x1f
#define EVEX_SHIFT_SRC1_SHIFT 5
#define EVEX_SHIFT_SRC2_SHIFT 10
#define EVEX_SHIFT_ELEM_SHIFT 15
#define EVEX_SHIFT_VL_SHIFT 17
#define EVEX_SHIFT_MASK_SHIFT 19
#define EVEX_SHIFT_ZERO (1U << 22)
#define EVEX_SHIFT_OP_SHIFT 23
#define EVEX_SHIFT_OP_MASK 0xf
#define EVEX_SHIFT_VARIABLE (1U << 27)

typedef enum EVEXPackedShiftOp {
    EVEX_SHIFT_LEFT,
    EVEX_SHIFT_RIGHT_LOGICAL,
    EVEX_SHIFT_RIGHT_ARITHMETIC,
    EVEX_ROTATE_LEFT,
    EVEX_ROTATE_RIGHT,
    EVEX_DOUBLE_SHIFT_LEFT,
    EVEX_DOUBLE_SHIFT_RIGHT,
    EVEX_SHIFT_BYTES_LEFT,
    EVEX_SHIFT_BYTES_RIGHT,
    EVEX_SHIFT_ALIGN_ELEMENTS,
    EVEX_SHIFT_OP_COUNT,
} EVEXPackedShiftOp;

/* Internal descriptor for register-only EVEX VPSHUFBITQMB. */
#define EVEX_BITSHUF_DST_SHIFT 0
#define EVEX_BITSHUF_SRC1_SHIFT 3
#define EVEX_BITSHUF_REG_MASK 0x1f
#define EVEX_BITSHUF_SRC2_SHIFT 8
#define EVEX_BITSHUF_VL_SHIFT 13
#define EVEX_BITSHUF_MASK_SHIFT 15

/* Internal descriptor for register-only EVEX VPTESTM/VPTESTNM. */
#define EVEX_MTEST_DST_SHIFT 0
#define EVEX_MTEST_SRC1_SHIFT 3
#define EVEX_MTEST_REG_MASK 0x1f
#define EVEX_MTEST_SRC2_SHIFT 8
#define EVEX_MTEST_ELEM_SHIFT 13
#define EVEX_MTEST_VL_SHIFT 15
#define EVEX_MTEST_MASK_SHIFT 17
#define EVEX_MTEST_NEGATED (1U << 20)

/* Internal descriptor for register-only EVEX VPTERNLOGD/VPTERNLOGQ. */
#define EVEX_TLOG_DST_SHIFT 0
#define EVEX_TLOG_REG_MASK 0x1f
#define EVEX_TLOG_SRC1_SHIFT 5
#define EVEX_TLOG_SRC2_SHIFT 10
#define EVEX_TLOG_ELEM_SHIFT 15
#define EVEX_TLOG_VL_SHIFT 17
#define EVEX_TLOG_MASK_SHIFT 19
#define EVEX_TLOG_ZERO (1U << 22)

/* Internal descriptor for register-only EVEX VPSHUFD/VPSHUFHW/VPSHUFLW. */
#define EVEX_SHUF_DST_SHIFT 0
#define EVEX_SHUF_REG_MASK 0x1f
#define EVEX_SHUF_SRC_SHIFT 5
#define EVEX_SHUF_VL_SHIFT 10
#define EVEX_SHUF_MASK_SHIFT 12
#define EVEX_SHUF_ZERO (1U << 15)
#define EVEX_SHUF_HIGH_WORDS (1U << 16)
#define EVEX_SHUF_DWORDS (1U << 17)

/* Internal descriptor for 128-bit-lane EVEX integer operations. */
#define EVEX_LANE_DST_SHIFT 0
#define EVEX_LANE_REG_MASK 0x1f
#define EVEX_LANE_SRC1_SHIFT 5
#define EVEX_LANE_SRC2_SHIFT 10
#define EVEX_LANE_VL_SHIFT 15
#define EVEX_LANE_MASK_SHIFT 17
#define EVEX_LANE_ZERO (1U << 20)
#define EVEX_LANE_OP_SHIFT 21
#define EVEX_LANE_OP_MASK 0x1f

typedef enum EVEXLaneIntOp {
    EVEX_LANE_PACKSSWB,
    EVEX_LANE_PACKSSDW,
    EVEX_LANE_PACKUSWB,
    EVEX_LANE_PACKUSDW,
    EVEX_LANE_UNPACK_LOW_B,
    EVEX_LANE_UNPACK_LOW_W,
    EVEX_LANE_UNPACK_LOW_D,
    EVEX_LANE_UNPACK_LOW_Q,
    EVEX_LANE_UNPACK_HIGH_B,
    EVEX_LANE_UNPACK_HIGH_W,
    EVEX_LANE_UNPACK_HIGH_D,
    EVEX_LANE_UNPACK_HIGH_Q,
    EVEX_LANE_SHUFFLE_BYTES,
    EVEX_LANE_ALIGN_RIGHT,
    EVEX_LANE_MADDUBSW,
    EVEX_LANE_MADDWD,
    EVEX_LANE_SADBW,
    EVEX_LANE_SHUFFLE_PS,
    EVEX_LANE_SHUFFLE_PD,
    EVEX_LANE_SHUFFLE_128_D,
    EVEX_LANE_SHUFFLE_128_Q,
    EVEX_LANE_INSERT_128_D,
    EVEX_LANE_INSERT_128_Q,
    EVEX_LANE_INSERT_256_D,
    EVEX_LANE_INSERT_256_Q,
    EVEX_LANE_EXTRACT_128_D,
    EVEX_LANE_EXTRACT_128_Q,
    EVEX_LANE_EXTRACT_256_D,
    EVEX_LANE_EXTRACT_256_Q,
    EVEX_LANE_DUP_LOW_D,
    EVEX_LANE_DUP_HIGH_D,
    EVEX_LANE_DUP_LOW_Q,
    EVEX_LANE_OP_COUNT,
} EVEXLaneIntOp;

/* Internal descriptor for 128-bit scalar lane extraction/insertion. */
#define EVEX_SCALAR_LANE_DST_SHIFT 0
#define EVEX_SCALAR_LANE_REG_MASK 0x1f
#define EVEX_SCALAR_LANE_SRC_SHIFT 5
#define EVEX_SCALAR_LANE_ELEM_SHIFT 10
#define EVEX_SCALAR_LANE_INDEX_SHIFT 12
#define EVEX_SCALAR_LANE_INDEX_MASK 0xf
#define EVEX_SCALAR_LANE_ZERO_MASK_SHIFT 16
#define EVEX_SCALAR_LANE_ZERO_MASK 0xf

/* Internal descriptor for masked EVEX VMOVSS/VMOVSD. */
#define EVEX_SCALAR_MOVE_DST_SHIFT 0
#define EVEX_SCALAR_MOVE_REG_MASK 0x1f
#define EVEX_SCALAR_MOVE_SRC1_SHIFT 5
#define EVEX_SCALAR_MOVE_SRC2_SHIFT 10
#define EVEX_SCALAR_MOVE_MASK_SHIFT 15
#define EVEX_SCALAR_MOVE_ZERO (1U << 18)
#define EVEX_SCALAR_MOVE_QWORD (1U << 19)

/* Internal descriptor for EVEX scalar and tuple broadcasts. */
#define EVEX_BCAST_DST_SHIFT 0
#define EVEX_BCAST_REG_MASK 0x1f
#define EVEX_BCAST_SRC_SHIFT 5
#define EVEX_BCAST_VL_SHIFT 10
#define EVEX_BCAST_MASK_SHIFT 12
#define EVEX_BCAST_ZERO (1U << 15)
#define EVEX_BCAST_ELEM_SHIFT 16
#define EVEX_BCAST_TUPLE_SHIFT 18
#define EVEX_BCAST_TUPLE_MASK 0x7

typedef enum EVEXCryptoOp {
    EVEX_CRYPTO_AES_DEC,
    EVEX_CRYPTO_AES_DEC_LAST,
    EVEX_CRYPTO_AES_ENC,
    EVEX_CRYPTO_AES_ENC_LAST,
    EVEX_CRYPTO_GF_MUL,
    EVEX_CRYPTO_GF_AFFINE,
    EVEX_CRYPTO_GF_AFFINE_INV,
    EVEX_CRYPTO_PCLMUL,
} EVEXCryptoOp;

/* Internal descriptor for EVEX VAES, GFNI, and VPCLMULQDQ. */
#define EVEX_CRYPTO_DST_SHIFT 0
#define EVEX_CRYPTO_REG_MASK 0x1f
#define EVEX_CRYPTO_SRC1_SHIFT 5
#define EVEX_CRYPTO_SRC2_SHIFT 10
#define EVEX_CRYPTO_VL_SHIFT 15
#define EVEX_CRYPTO_MASK_SHIFT 17
#define EVEX_CRYPTO_ZERO (1U << 20)
#define EVEX_CRYPTO_BROADCAST (1U << 21)
#define EVEX_CRYPTO_OP_SHIFT 22
#define EVEX_CRYPTO_OP_MASK 0x7

/* Internal descriptor for EVEX vector/mask-register conversions. */
#define EVEX_MCONV_DST_SHIFT 0
#define EVEX_MCONV_REG_MASK 0x1f
#define EVEX_MCONV_SRC_SHIFT 5
#define EVEX_MCONV_ELEM_SHIFT 10
#define EVEX_MCONV_VL_SHIFT 12
#define EVEX_MCONV_OP_SHIFT 14
#define EVEX_MCONV_OP_MASK 0x3

typedef enum EVEXMaskConvertOp {
    EVEX_MCONV_MASK_TO_VECTOR,
    EVEX_MCONV_VECTOR_TO_MASK,
    EVEX_MCONV_BROADCAST_MASK,
    EVEX_MCONV_OP_COUNT,
} EVEXMaskConvertOp;

/* Internal descriptor for register-only EVEX widening integer moves. */
#define EVEX_WIDEN_DST_SHIFT 0
#define EVEX_WIDEN_REG_MASK 0x1f
#define EVEX_WIDEN_SRC_SHIFT 5
#define EVEX_WIDEN_INPUT_SHIFT 10
#define EVEX_WIDEN_OUTPUT_SHIFT 12
#define EVEX_WIDEN_VL_SHIFT 14
#define EVEX_WIDEN_MASK_SHIFT 16
#define EVEX_WIDEN_ZERO (1U << 19)
#define EVEX_WIDEN_SIGNED (1U << 20)

/* Internal descriptor for register-only EVEX narrowing integer moves. */
#define EVEX_NARROW_DST_SHIFT 0
#define EVEX_NARROW_REG_MASK 0x1f
#define EVEX_NARROW_SRC_SHIFT 5
#define EVEX_NARROW_INPUT_SHIFT 10
#define EVEX_NARROW_OUTPUT_SHIFT 12
#define EVEX_NARROW_VL_SHIFT 14
#define EVEX_NARROW_MASK_SHIFT 16
#define EVEX_NARROW_ZERO (1U << 19)
#define EVEX_NARROW_MODE_SHIFT 20
#define EVEX_NARROW_MODE_MASK 0x3

typedef enum EVEXNarrowMode {
    EVEX_NARROW_TRUNCATE,
    EVEX_NARROW_SATURATE_SIGNED,
    EVEX_NARROW_SATURATE_UNSIGNED,
    EVEX_NARROW_MODE_COUNT,
} EVEXNarrowMode;

/* Internal descriptor for register-only EVEX packed integer comparisons. */
#define EVEX_PCMP_DST_SHIFT 0
#define EVEX_PCMP_SRC1_SHIFT 3
#define EVEX_PCMP_REG_MASK 0x1f
#define EVEX_PCMP_SRC2_SHIFT 8
#define EVEX_PCMP_ELEM_SHIFT 13
#define EVEX_PCMP_VL_SHIFT 15
#define EVEX_PCMP_MASK_SHIFT 17
#define EVEX_PCMP_PRED_SHIFT 20
#define EVEX_PCMP_UNSIGNED (1U << 23)

/* Internal descriptor for EVEX compress/expand operations. */
#define EVEX_CE_DST_SHIFT 0
#define EVEX_CE_REG_MASK 0x1f
#define EVEX_CE_SRC_SHIFT 5
#define EVEX_CE_ELEM_SHIFT 10
#define EVEX_CE_VL_SHIFT 12
#define EVEX_CE_MASK_SHIFT 14
#define EVEX_CE_ZERO (1U << 17)
#define EVEX_CE_EXPAND (1U << 18)
#define EVEX_CE_STACK (1U << 19)

/* Internal descriptor for EVEX 14-bit approximations. */
#define EVEX_APPROX14_DST_SHIFT 0
#define EVEX_APPROX14_REG_MASK 0x1f
#define EVEX_APPROX14_SRC1_SHIFT 5
#define EVEX_APPROX14_SRC2_SHIFT 10
#define EVEX_APPROX14_VL_SHIFT 15
#define EVEX_APPROX14_MASK_SHIFT 17
#define EVEX_APPROX14_DOUBLE (1U << 20)
#define EVEX_APPROX14_RSQRT (1U << 21)
#define EVEX_APPROX14_SCALAR (1U << 22)
#define EVEX_APPROX14_ZERO (1U << 23)
#define EVEX_APPROX14_BROADCAST (1U << 24)

/* Internal descriptor for EVEX single/double floating-point arithmetic. */
#define EVEX_FP_ARITH_DST_SHIFT 0
#define EVEX_FP_ARITH_REG_MASK 0x1f
#define EVEX_FP_ARITH_SRC1_SHIFT 5
#define EVEX_FP_ARITH_SRC2_SHIFT 10
#define EVEX_FP_ARITH_VL_SHIFT 15
#define EVEX_FP_ARITH_MASK_SHIFT 17
#define EVEX_FP_ARITH_OP_SHIFT 20
#define EVEX_FP_ARITH_OP_MASK 0x7
#define EVEX_FP_ARITH_DOUBLE (1U << 23)
#define EVEX_FP_ARITH_SCALAR (1U << 24)
#define EVEX_FP_ARITH_ZERO (1U << 25)
#define EVEX_FP_ARITH_SAE (1U << 26)
#define EVEX_FP_ARITH_RC_SHIFT 27
#define EVEX_FP_ARITH_RC_MASK 0x3
#define EVEX_FP_ARITH_BROADCAST (1U << 29)

typedef enum EVEXFPArithOp {
    EVEX_FP_ARITH_ADD,
    EVEX_FP_ARITH_SUB,
    EVEX_FP_ARITH_MUL,
    EVEX_FP_ARITH_DIV,
    EVEX_FP_ARITH_MIN,
    EVEX_FP_ARITH_MAX,
    EVEX_FP_ARITH_SQRT,
    EVEX_FP_ARITH_OP_COUNT,
} EVEXFPArithOp;

/* Internal descriptor for EVEX FMA3 operations. */
#define EVEX_FMA_DST_SHIFT 0
#define EVEX_FMA_REG_MASK 0x1f
#define EVEX_FMA_SRC1_SHIFT 5
#define EVEX_FMA_SRC2_SHIFT 10
#define EVEX_FMA_VL_SHIFT 15
#define EVEX_FMA_MASK_SHIFT 17
#define EVEX_FMA_PERM_SHIFT 20
#define EVEX_FMA_VARIANT_SHIFT 22
#define EVEX_FMA_VARIANT_MASK 0x7
#define EVEX_FMA_DOUBLE (1U << 25)
#define EVEX_FMA_SCALAR (1U << 26)
#define EVEX_FMA_ZERO (1U << 27)
#define EVEX_FMA_SAE (1U << 28)
#define EVEX_FMA_RC_SHIFT 29
#define EVEX_FMA_RC_MASK 0x3
#define EVEX_FMA_BROADCAST (1U << 31)

/* Internal descriptor for the Knights Mill four-register source groups. */
#define EVEX_FOUR_DST_SHIFT 0
#define EVEX_FOUR_REG_MASK 0x1f
#define EVEX_FOUR_SRC_SHIFT 5
#define EVEX_FOUR_MASK_SHIFT 10
#define EVEX_FOUR_ZERO (1U << 13)
#define EVEX_FOUR_SCALAR (1U << 14)
#define EVEX_FOUR_NEGATIVE (1U << 15)
#define EVEX_FOUR_SATURATING (1U << 16)

/* Internal descriptor for VFPCLASS mask results. */
#define EVEX_FPCLASS_DST_SHIFT 0
#define EVEX_FPCLASS_SRC_SHIFT 3
#define EVEX_FPCLASS_REG_MASK 0x1f
#define EVEX_FPCLASS_VL_SHIFT 8
#define EVEX_FPCLASS_MASK_SHIFT 10
#define EVEX_FPCLASS_DOUBLE (1U << 13)
#define EVEX_FPCLASS_SCALAR (1U << 14)
#define EVEX_FPCLASS_BROADCAST (1U << 15)

/* Internal descriptor for EVEX scalar COMI/UCOMI. */
#define EVEX_COMI_LEFT_SHIFT 0
#define EVEX_COMI_RIGHT_SHIFT 5
#define EVEX_COMI_REG_MASK 0x1f
#define EVEX_COMI_DOUBLE (1U << 10)
#define EVEX_COMI_QUIET (1U << 11)
#define EVEX_COMI_SAE (1U << 12)

/* Internal descriptor for EVEX floating-point comparisons. */
#define EVEX_FCMP_DST_SHIFT 0
#define EVEX_FCMP_SRC1_SHIFT 3
#define EVEX_FCMP_SRC2_SHIFT 8
#define EVEX_FCMP_REG_MASK 0x1f
#define EVEX_FCMP_VL_SHIFT 13
#define EVEX_FCMP_MASK_SHIFT 15
#define EVEX_FCMP_DOUBLE (1U << 18)
#define EVEX_FCMP_SCALAR (1U << 19)
#define EVEX_FCMP_SAE (1U << 20)
#define EVEX_FCMP_BROADCAST (1U << 21)
#define EVEX_FCMP_STACK (1U << 22)

/* Internal descriptor for register-destination EVEX vector conversions. */
#define EVEX_CVT_DST_SHIFT 0
#define EVEX_CVT_REG_MASK 0x1f
#define EVEX_CVT_SRC_SHIFT 5
#define EVEX_CVT_VL_SHIFT 10
#define EVEX_CVT_MASK_SHIFT 12
#define EVEX_CVT_SRC_TYPE_SHIFT 15
#define EVEX_CVT_DST_TYPE_SHIFT 18
#define EVEX_CVT_TYPE_MASK 0x7
#define EVEX_CVT_ZERO (1U << 21)
#define EVEX_CVT_TRUNCATE (1U << 22)
#define EVEX_CVT_SAE (1U << 23)
#define EVEX_CVT_RC_SHIFT 24
#define EVEX_CVT_RC_MASK 0x3
#define EVEX_CVT_BROADCAST (1U << 26)
#define EVEX_CVT_EMBEDDED_RC (1U << 27)

typedef enum EVEXConvertType {
    EVEX_CVT_I32,
    EVEX_CVT_U32,
    EVEX_CVT_I64,
    EVEX_CVT_U64,
    EVEX_CVT_F16,
    EVEX_CVT_F32,
    EVEX_CVT_F64,
    EVEX_CVT_TYPE_COUNT,
} EVEXConvertType;

/* Internal descriptor for EVEX scalar conversions. */
#define EVEX_SCVT_DST_SHIFT 0
#define EVEX_SCVT_REG_MASK 0x1f
#define EVEX_SCVT_SRC1_SHIFT 5
#define EVEX_SCVT_SRC2_SHIFT 10
#define EVEX_SCVT_MASK_SHIFT 15
#define EVEX_SCVT_SRC_TYPE_SHIFT 18
#define EVEX_SCVT_DST_TYPE_SHIFT 21
#define EVEX_SCVT_TYPE_MASK 0x7
#define EVEX_SCVT_ZERO (1U << 24)
#define EVEX_SCVT_TRUNCATE (1U << 25)
#define EVEX_SCVT_SAE (1U << 26)
#define EVEX_SCVT_EMBEDDED_RC (1U << 27)
#define EVEX_SCVT_RC_SHIFT 28
#define EVEX_SCVT_RC_MASK 0x3
#define EVEX_SCVT_GPR_SOURCE (1U << 30)
#define EVEX_SCVT_GPR_DESTINATION (1U << 31)

/* Internal descriptor for EVEX VRANGE operations. */
#define EVEX_RANGE_DST_SHIFT 0
#define EVEX_RANGE_REG_MASK 0x1f
#define EVEX_RANGE_SRC1_SHIFT 5
#define EVEX_RANGE_SRC2_SHIFT 10
#define EVEX_RANGE_VL_SHIFT 15
#define EVEX_RANGE_MASK_SHIFT 17
#define EVEX_RANGE_IMM_SHIFT 20
#define EVEX_RANGE_DOUBLE (1U << 24)
#define EVEX_RANGE_SCALAR (1U << 25)
#define EVEX_RANGE_ZERO (1U << 26)
#define EVEX_RANGE_SAE (1U << 27)
#define EVEX_RANGE_BROADCAST (1U << 28)

/* Internal descriptor for EVEX VFIXUPIMM/VREDUCE/VRNDSCALE operations. */
#define EVEX_FP_TRANSFORM_DST_SHIFT 0
#define EVEX_FP_TRANSFORM_REG_MASK 0x1f
#define EVEX_FP_TRANSFORM_SRC1_SHIFT 5
#define EVEX_FP_TRANSFORM_SRC2_SHIFT 10
#define EVEX_FP_TRANSFORM_VL_SHIFT 15
#define EVEX_FP_TRANSFORM_MASK_SHIFT 17
#define EVEX_FP_TRANSFORM_KIND_SHIFT 20
#define EVEX_FP_TRANSFORM_KIND_MASK 0x3
#define EVEX_FP_TRANSFORM_DOUBLE (1U << 22)
#define EVEX_FP_TRANSFORM_SCALAR (1U << 23)
#define EVEX_FP_TRANSFORM_ZERO (1U << 24)
#define EVEX_FP_TRANSFORM_SAE (1U << 25)
#define EVEX_FP_TRANSFORM_BROADCAST (1U << 26)

typedef enum EVEXFPTransformKind {
    EVEX_FP_TRANSFORM_FIXUP,
    EVEX_FP_TRANSFORM_REDUCE,
    EVEX_FP_TRANSFORM_ROUNDSCALE,
} EVEXFPTransformKind;

/* Internal descriptor for EVEX VGETEXP/VGETMANT operations. */
#define EVEX_GET_FP_DST_SHIFT 0
#define EVEX_GET_FP_REG_MASK 0x1f
#define EVEX_GET_FP_SRC1_SHIFT 5
#define EVEX_GET_FP_SRC2_SHIFT 10
#define EVEX_GET_FP_VL_SHIFT 15
#define EVEX_GET_FP_MASK_SHIFT 17
#define EVEX_GET_FP_IMM_SHIFT 20
#define EVEX_GET_FP_DOUBLE (1U << 24)
#define EVEX_GET_FP_SCALAR (1U << 25)
#define EVEX_GET_FP_ZERO (1U << 26)
#define EVEX_GET_FP_SAE (1U << 27)
#define EVEX_GET_FP_BROADCAST (1U << 28)
#define EVEX_GET_FP_MANTISSA (1U << 29)

/* Internal descriptor for EVEX VSCALEF operations. */
#define EVEX_SCALEF_DST_SHIFT 0
#define EVEX_SCALEF_REG_MASK 0x1f
#define EVEX_SCALEF_SRC1_SHIFT 5
#define EVEX_SCALEF_SRC2_SHIFT 10
#define EVEX_SCALEF_VL_SHIFT 15
#define EVEX_SCALEF_MASK_SHIFT 17
#define EVEX_SCALEF_DOUBLE (1U << 20)
#define EVEX_SCALEF_SCALAR (1U << 21)
#define EVEX_SCALEF_ZERO (1U << 22)
#define EVEX_SCALEF_SAE (1U << 23)
#define EVEX_SCALEF_BROADCAST (1U << 24)
#define EVEX_SCALEF_RC_SHIFT 25
#define EVEX_SCALEF_RC_MASK 0x3

/* Internal descriptor for EVEX 28-bit approximations and VEXP2.  Packed
 * forms are always 512 bits; scalar forms are LLIG. */
#define EVEX_APPROX28_DST_SHIFT 0
#define EVEX_APPROX28_REG_MASK 0x1f
#define EVEX_APPROX28_SRC1_SHIFT 5
#define EVEX_APPROX28_SRC2_SHIFT 10
#define EVEX_APPROX28_MASK_SHIFT 15
#define EVEX_APPROX28_DOUBLE (1U << 18)
#define EVEX_APPROX28_RSQRT (1U << 19)
#define EVEX_APPROX28_EXP2 (1U << 20)
#define EVEX_APPROX28_SCALAR (1U << 21)
#define EVEX_APPROX28_ZERO (1U << 22)
#define EVEX_APPROX28_SAE (1U << 23)
#define EVEX_APPROX28_BROADCAST (1U << 24)

/* Internal descriptor for register-only promoted APX scalar operations. */
#define APX_SCALAR_DST_SHIFT 0
#define APX_SCALAR_REG_MASK 0x1f
#define APX_SCALAR_SRC1_SHIFT 5
#define APX_SCALAR_SRC2_SHIFT 10
#define APX_SCALAR_WIDTH_SHIFT 15
#define APX_SCALAR_OP_SHIFT 17
#define APX_SCALAR_OP_MASK 0x3f
#define APX_SCALAR_NO_FLAGS (1U << 23)
#define APX_SCALAR_COUNT_CL (1U << 24)

typedef enum APXScalarOp {
    APX_SCALAR_INC,
    APX_SCALAR_DEC,
    APX_SCALAR_NOT,
    APX_SCALAR_NEG,
    APX_SCALAR_ROL,
    APX_SCALAR_ROR,
    APX_SCALAR_RCL,
    APX_SCALAR_RCR,
    APX_SCALAR_SHL,
    APX_SCALAR_SHR,
    APX_SCALAR_SAR,
    APX_SCALAR_SHLD,
    APX_SCALAR_SHRD,
    APX_SCALAR_IMUL,
    APX_SCALAR_ADCX,
    APX_SCALAR_ADOX,
    APX_SCALAR_ANDN,
    APX_SCALAR_BEXTR,
    APX_SCALAR_BLSR,
    APX_SCALAR_BLSMSK,
    APX_SCALAR_BLSI,
    APX_SCALAR_BZHI,
    APX_SCALAR_PDEP,
    APX_SCALAR_PEXT,
    APX_SCALAR_SARX,
    APX_SCALAR_SHLX,
    APX_SCALAR_SHRX,
    APX_SCALAR_RORX,
    APX_SCALAR_LZCNT,
    APX_SCALAR_TZCNT,
    APX_SCALAR_POPCNT,
    APX_SCALAR_MULX,
    APX_SCALAR_OP_COUNT,
} APXScalarOp;

/* Internal descriptor for APX PUSH2/POP2 helpers. */
#define APX_PAIR_V_SHIFT 0
#define APX_PAIR_REG_MASK 0x1f
#define APX_PAIR_B_SHIFT 5
#define APX_PAIR_PUSH (1U << 10)

/* Internal descriptor for single-register REX2 PUSH/POP stack checks. */
#define APX_PUSH_POP_PUSH (1U << 0)
#define APX_PUSH_POP_16 (1U << 1)

/* Internal descriptor for APX memory-address exception classification. */
#define APX_MEMORY_SS (1U << 0)
#define APX_MEMORY_TUPLE (1U << 1)
#define APX_MEMORY_ACCESS_BYTES_MASK 0xffU
#define APX_MEMORY_MODULO_ELEMENTS_SHIFT 8

/* Internal descriptor for ENQCMD/ENQCMDS. */
#define APX_ENQUEUE_SOURCE_SS (1U << 0)
#define APX_ENQUEUE_SUPERVISOR (1U << 1)

/* Internal descriptor for APX MOVDIR64B. */
#define APX_MOVDIR64B_DST_SHIFT 0
#define APX_MOVDIR64B_REG_MASK 0x1f
#define APX_MOVDIR64B_ADDRESS32 (1U << 5)

/* Internal descriptor for APX CMPccXADD. */
#define APX_CMPCC_CONDITION_SHIFT 0
#define APX_CMPCC_CONDITION_MASK X86_CONDITION_MASK
#define APX_CMPCC_COMPARE_SHIFT 4
#define APX_CMPCC_ADD_SHIFT 9
#define APX_CMPCC_REG_MASK 0x1f
#define APX_CMPCC_64 (1U << 14)
#define APX_CMPCC_PARALLEL (1U << 15)

/* CPU can't have 0xFFFFFFFF APIC ID, use that value to distinguish
 * that APIC ID hasn't been set yet
 */
#define UNASSIGNED_APIC_ID 0xFFFFFFFF

typedef union X86LegacyXSaveArea {
    struct {
        uint16_t fcw;
        uint16_t fsw;
        uint8_t ftw;
        uint8_t reserved;
        uint16_t fpop;
        uint64_t fpip;
        uint64_t fpdp;
        uint32_t mxcsr;
        uint32_t mxcsr_mask;
        FPReg fpregs[8];
        uint8_t xmm_regs[16][16];
    };
    uint8_t data[512];
} X86LegacyXSaveArea;

typedef struct X86XSaveHeader {
    uint64_t xstate_bv;
    uint64_t xcomp_bv;
    uint64_t reserve0;
    uint8_t reserved[40];
} X86XSaveHeader;

/* Ext. save area 2: AVX State */
typedef struct XSaveAVX {
    uint8_t ymmh[16][16];
} XSaveAVX;

/* Ext. save area 3: BNDREG */
typedef struct XSaveBNDREG {
    BNDReg bnd_regs[4];
} XSaveBNDREG;

/* Ext. save area 4: BNDCSR */
typedef union XSaveBNDCSR {
    BNDCSReg bndcsr;
    uint8_t data[64];
} XSaveBNDCSR;

/* Ext. save area 19: APX EGPR state.  It reuses the retired MPX area. */
typedef struct XSaveAPX {
    uint64_t egprs[16];
} XSaveAPX;

/* Ext. save area 5: Opmask */
typedef struct XSaveOpmask {
    uint64_t opmask_regs[NB_OPMASK_REGS];
} XSaveOpmask;

/* Ext. save area 6: ZMM_Hi256 */
typedef struct XSaveZMM_Hi256 {
    uint8_t zmm_hi256[16][32];
} XSaveZMM_Hi256;

/* Ext. save area 7: Hi16_ZMM */
typedef struct XSaveHi16_ZMM {
    uint8_t hi16_zmm[16][64];
} XSaveHi16_ZMM;

/* Ext. save area 9: PKRU state */
typedef struct XSavePKRU {
    uint32_t pkru;
    uint32_t padding;
} XSavePKRU;

/* Ext. save area 17: AMX tile configuration state */
typedef struct XSaveXTILECFG {
    uint8_t xtilecfg[64];
} XSaveXTILECFG;

/* Ext. save area 18: AMX tile data state */
typedef struct XSaveXTILEDATA {
    uint8_t xtiledata[8][1024];
} XSaveXTILEDATA;

typedef struct X86XSaveArea {
    X86LegacyXSaveArea legacy;
    X86XSaveHeader header;

    /* Extended save areas: */

    /* AVX State: */
    XSaveAVX avx_state;
    uint8_t padding[960 - 576 - sizeof(XSaveAVX)];
    union {
        struct {
            /* MPX State: */
            XSaveBNDREG bndreg_state;
            XSaveBNDCSR bndcsr_state;
        };
        XSaveAPX apx_state;
    };
    /* AVX-512 State: */
    XSaveOpmask opmask_state;
    XSaveZMM_Hi256 zmm_hi256_state;
    XSaveHi16_ZMM hi16_zmm_state;
    /* PKRU State: */
    XSavePKRU pkru_state;
    uint8_t padding2[0x38];
    /* AMX State: */
    XSaveXTILECFG xtilecfg_state;
    XSaveXTILEDATA xtiledata_state;
} X86XSaveArea;

QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, avx_state) != 0x240);
QEMU_BUILD_BUG_ON(sizeof(XSaveAVX) != 0x100);
QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, bndreg_state) != 0x3c0);
QEMU_BUILD_BUG_ON(sizeof(XSaveBNDREG) != 0x40);
QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, bndcsr_state) != 0x400);
QEMU_BUILD_BUG_ON(sizeof(XSaveBNDCSR) != 0x40);
QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, apx_state) != 0x3c0);
QEMU_BUILD_BUG_ON(sizeof(XSaveAPX) != 0x80);
QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, opmask_state) != 0x440);
QEMU_BUILD_BUG_ON(sizeof(XSaveOpmask) != 0x40);
QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, zmm_hi256_state) != 0x480);
QEMU_BUILD_BUG_ON(sizeof(XSaveZMM_Hi256) != 0x200);
QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, hi16_zmm_state) != 0x680);
QEMU_BUILD_BUG_ON(sizeof(XSaveHi16_ZMM) != 0x400);
QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, pkru_state) != 0xA80);
QEMU_BUILD_BUG_ON(sizeof(XSavePKRU) != 0x8);
QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, xtilecfg_state) != 0xAC0);
QEMU_BUILD_BUG_ON(sizeof(XSaveXTILECFG) != 0x40);
QEMU_BUILD_BUG_ON(offsetof(X86XSaveArea, xtiledata_state) != 0xB00);
QEMU_BUILD_BUG_ON(sizeof(XSaveXTILEDATA) != 0x2000);
QEMU_BUILD_BUG_ON(sizeof(X86XSaveArea) != 0x2B00);

typedef enum TPRAccess {
    TPR_ACCESS_READ,
    TPR_ACCESS_WRITE,
} TPRAccess;

/* Cache information data structures: */

enum CacheType {
    DATA_CACHE,
    INSTRUCTION_CACHE,
    UNIFIED_CACHE
};

typedef struct CPUCacheInfo {
    enum CacheType type;
    uint8_t level;
    /* Size in bytes */
    uint32_t size;
    /* Line size, in bytes */
    uint16_t line_size;
    /*
     * Associativity.
     * Note: representation of fully-associative caches is not implemented
     */
    uint8_t associativity;
    /* Physical line partitions. CPUID[0x8000001D].EBX, CPUID[4].EBX */
    uint8_t partitions;
    /* Number of sets. CPUID[0x8000001D].ECX, CPUID[4].ECX */
    uint32_t sets;
    /*
     * Lines per tag.
     * AMD-specific: CPUID[0x80000005], CPUID[0x80000006].
     * (Is this synonym to @partitions?)
     */
    uint8_t lines_per_tag;

    /* Self-initializing cache */
    bool self_init;
    /*
     * WBINVD/INVD is not guaranteed to act upon lower level caches of
     * non-originating threads sharing this cache.
     * CPUID[4].EDX[bit 0], CPUID[0x8000001D].EDX[bit 0]
     */
    bool no_invd_sharing;
    /*
     * Cache is inclusive of lower cache levels.
     * CPUID[4].EDX[bit 1], CPUID[0x8000001D].EDX[bit 1].
     */
    bool inclusive;
    /*
     * A complex function is used to index the cache, potentially using all
     * address bits.  CPUID[4].EDX[bit 2].
     */
    bool complex_indexing;
} CPUCacheInfo;


typedef struct CPUCaches {
        CPUCacheInfo *l1d_cache;
        CPUCacheInfo *l1i_cache;
        CPUCacheInfo *l2_cache;
        CPUCacheInfo *l3_cache;
} CPUCaches;

typedef struct CPUX86State {
    /* standard registers */
    target_ulong regs[CPU_NB_REGS];
    target_ulong eip;
    target_ulong eflags; /* eflags register. During CPU emulation, CC
                        flags and DF are set to zero because they are
                        stored elsewhere */

    /* emulator internal eflags handling */
    target_ulong cc_dst;
    target_ulong cc_src;
    target_ulong cc_src2;
    uint32_t cc_op;
    int32_t df; /* D flag : 1 if D = 0, -1 if D = 1 */
    uint32_t hflags; /* TB flags, see HF_xxx constants. These flags
                        are known at translation time. */
    uint32_t hflags2; /* various other flags, see HF2_xxx constants. */

    /* What blocks are known by of CS: see x86_cs_key. Here it is next to eip
     * and hflags, which the look-up of a block reads with it. */
    target_ulong cs_key;

    target_ulong cc_inc; /* see CC_OP_KEEPS_C */

    /* segments */
    SegmentCache segs[6]; /* selector values */
    /* What each segment register lets an access use: see X86SegBounds. */
    X86SegBounds seg_bounds[6][X86_SEG_BOUNDS];
    SegmentCache ldt;
    SegmentCache tr;
    SegmentCache gdt; /* only base and limit are used */
    SegmentCache idt; /* only base and limit are used */

    target_ulong cr[9]; /* NOTE: cr1, cr5-cr7 are not used */
    int32_t a20_mask;

    BNDReg bnd_regs[4];
    BNDCSReg bndcs_regs;
    uint64_t msr_bndcfgs;
    uint64_t efer;

    /* Beginning of state preserved by INIT (dummy marker).  */
    int start_init_save;

    /* FPU state */
    unsigned int fpstt; /* top of stack index */
    uint16_t fpus;
    uint16_t fpuc;
    uint8_t fptags[8];   /* 0 = valid, 1 = empty */
    FPReg fpregs[8];
    /* KVM-only so far */
    uint16_t fpop;
    uint16_t fpcs;
    uint16_t fpds;
    uint64_t fpip;
    uint64_t fpdp;

    /* emulator internal variables */
    float_status fp_status;
    floatx80 ft0;
    bool ft0_denormal; /* FT0 was loaded from a denormal m32 or m64 */
    bool ft0_empty;    /* FT0 was copied from an empty register */
    /* The current x87 instruction raised an unmasked exception that leaves
     * its destination, its memory operand and the stack as they were: it
     * neither stores nor pops. Translated code clears it first. */
    bool fpu_cancel;
    /* The status word an x87 store leaves once its memory is written:
     * from the helper that converts, for translated code after the store. */
    uint16_t fpus_store;

    float_status mmx_status; /* for 3DNow! float ops */
    float_status sse_status;
    uint32_t mxcsr;
    /*
     * The host has executed an SSE instruction of the guest, and x86_sse_news
     * does it instead if one of these bits is set in the host's MXCSR: a flag
     * that MXCSR does not have yet, or a mode, which a callback can change.
     * While MXCSR has a mode itself, for which the block may not have been
     * translated, a mask is among them. The host's MXCSR has it always.
     */
    uint32_t sse_news;
    uint32_t sse_csr; /* the host's MXCSR behind such an instruction */
    uint64_t sse_int; /* the integer that one converts */
    /* Translated code moves 128 bits of them at once. */
    ZMMReg QEMU_ALIGN(16, xmm_regs[CPU_NB_REGS == 8 ? 8 : 32]);
    ZMMReg QEMU_ALIGN(16, xmm_t0);
    MMXReg mmx_t0;

    /*
     * YMM is not supported by QEMU at all
     * As of qemu 5.0.1, ymmh_regs is nowhere used.
     */
    XMMReg ymmh_regs[CPU_NB_REGS];          /* currently not in use */

    uint64_t opmask_regs[NB_OPMASK_REGS];
    YMMReg zmmh_regs[CPU_NB_REGS];          /* currently not in use */
    ZMMReg hi16_zmm_regs[CPU_NB_REGS];      /* currently not in use */

    /* Intel AMX state uses the architectural XSAVE component layouts:
     * one 64-byte TILECFG and eight independent 1024-byte tiles. */
    uint8_t xtilecfg[64];
    uint8_t xtiledata[8][1024];

    /* sysenter registers */
    uint32_t sysenter_cs;
    target_ulong sysenter_esp;
    target_ulong sysenter_eip;
    uint64_t star;

    uint64_t vm_hsave;

#ifdef TARGET_X86_64
    target_ulong lstar;
    target_ulong cstar;
    target_ulong fmask;
    target_ulong kernelgsbase;
#endif

    uint64_t tsc;
    uint64_t tsc_adjust;
    uint64_t tsc_deadline;
    uint64_t tsc_aux;

    uint64_t xcr0;
    /* The XSAVE components in use, which contexts save. */
    uint64_t xstate_bv;

    uint64_t mcg_status;
    uint64_t msr_ia32_misc_enable;
    uint64_t msr_ia32_feature_control;
    uint32_t msr_ia32_pasid;

    uint64_t msr_fixed_ctr_ctrl;
    uint64_t msr_global_ctrl;
    uint64_t msr_global_status;
    uint64_t msr_global_ovf_ctrl;
    uint64_t msr_fixed_counters[MAX_FIXED_COUNTERS];
    uint64_t msr_gp_counters[MAX_GP_COUNTERS];
    uint64_t msr_gp_evtsel[MAX_GP_COUNTERS];

    uint64_t pat;
    uint32_t smbase;
    uint64_t msr_smi_count;

    uint32_t pkru;
    uint32_t tsx_ctrl;

    uint64_t spec_ctrl;
    uint64_t virt_ssbd;

    /* End of state preserved by INIT (dummy marker).  */
    int end_init_save;

    uint64_t system_time_msr;
    uint64_t wall_clock_msr;
    uint64_t steal_time_msr;
    uint64_t async_pf_en_msr;
    uint64_t pv_eoi_en_msr;
    uint64_t poll_control_msr;

    /* exception/interrupt handling */
    int error_code;
    int exception_is_int;
    target_ulong exception_next_eip;
    target_ulong dr[8]; /* debug registers; note dr4 and dr5 are unused */
    union {
        struct CPUBreakpoint *cpu_breakpoint[4];
        struct CPUWatchpoint *cpu_watchpoint[4];
    }; /* break/watchpoints for dr[0..3] */
    int old_exception;  /* exception in flight */

    uint64_t vm_vmcb;
    uint64_t tsc_offset;
    uint64_t intercept;
    uint16_t intercept_cr_read;
    uint16_t intercept_cr_write;
    uint16_t intercept_dr_read;
    uint16_t intercept_dr_write;
    uint32_t intercept_exceptions;
    uint64_t nested_cr3;
    uint32_t nested_pg_mode;
    uint8_t v_tpr;
    /* Of a guest's virtual interrupt: its priority, 16 when it ignores the
     * task priority, and the task priority that holds it back. */
    uint8_t v_intr_prio;
    uint8_t v_intr_tpr;

    uintptr_t retaddr;

#ifdef TARGET_X86_64
    /* APX R16-R31 are kept separate so the established R0-R15 offsets and
     * CPU_NB_REGS-dependent TCG/vector state remain ABI-stable. */
    uint64_t apx_regs[16];
#endif

    /* Fields up to this point are cleared by a CPU reset */
    int end_reset_fields;

    /* Fields after this point are preserved across CPU reset. */

    /* An operand that translated code leaves to a helper to address and check
     * part by part, see segmented-operand.h: its offset, and in operand_seg
     * bit 0 when its segment has bounds or its offset wraps, the segment
     * register from bit 8, and bit 16 for 16-bit addresses. The helper takes
     * it. */
    target_ulong operand_ea;
    uint32_t operand_seg;

    /* processor features (e.g. for CPUID insn) */
    /* Minimum cpuid leaf 7 value */
    uint32_t cpuid_level_func7;
    /* Actual cpuid leaf 7 value */
    uint32_t cpuid_min_level_func7;
    /* Minimum level/xlevel/xlevel2, based on CPU model + features */
    uint32_t cpuid_min_level, cpuid_min_xlevel, cpuid_min_xlevel2;
    /* Maximum level/xlevel/xlevel2 value for auto-assignment: */
    uint32_t cpuid_max_level, cpuid_max_xlevel, cpuid_max_xlevel2;
    /* Actual level/xlevel/xlevel2 value: */
    uint32_t cpuid_level, cpuid_xlevel, cpuid_xlevel2;
    uint32_t cpuid_vendor1;
    uint32_t cpuid_vendor2;
    uint32_t cpuid_vendor3;
    uint32_t cpuid_version;
    FeatureWordArray features;
    /* Features that were explicitly enabled/disabled */
    FeatureWordArray user_features;
    uint32_t cpuid_model[12];
    /* Cache information for CPUID.  When legacy-cache=on, the cache data
     * on each CPUID leaf will be different, because we keep compatibility
     * with old QEMU versions.
     */
    CPUCaches cache_info_cpuid2, cache_info_cpuid4, cache_info_amd;

    /* MTRRs */
    uint64_t mtrr_fixed[11];
    uint64_t mtrr_deftype;
    MTRRVar mtrr_var[MSR_MTRRcap_VCNT];

    /* For KVM */
    uint32_t mp_state;
    int32_t exception_nr;
    int32_t interrupt_injected;
    uint8_t soft_interrupt;
    uint8_t exception_pending;
    uint8_t exception_injected;
    uint8_t has_error_code;
    uint8_t exception_has_payload;
    uint64_t exception_payload;
    uint32_t ins_len;
    uint32_t sipi_vector;
    bool tsc_valid;
    int64_t tsc_khz;
    int64_t user_tsc_khz; /* for sanity check only */

    uint64_t mcg_cap;
    uint64_t mcg_ctl;
    uint64_t mcg_ext_ctl;
    uint64_t mce_banks[MCE_BANKS_DEF*4];

    /* vmstate */
    uint16_t fpus_vmstate;
    uint16_t fptag_vmstate;
    uint16_t fpregs_format_vmstate;

    uint64_t xss;
    uint32_t umwait;

    TPRAccess tpr_access_type;

    unsigned nr_dies;
    unsigned nr_nodes;
    unsigned pkg_offset;

    // Unicorn engine
    struct uc_struct *uc;

    /* While MXCSR unmasks an exception, what an SSE or AVX instruction may
     * write, saved before it and restored if it raises an unmasked
     * exception: the XMM registers its ModRM byte names, the MMX register
     * its reg field names, the general registers and CC_SRC. */
    struct {
        ZMMReg xmm[2];
        FPReg mmx;
        target_ulong regs[CPU_NB_REGS];
        target_ulong cc_src;
        uint8_t index[2];
    } simd_undo;
} CPUX86State;

/* MSVC C rejects an indexed offsetof in a compile-time array bound. */
#define X86_STATE_ARRAY_OFFSET(field, index)                                  \
    (offsetof(CPUX86State, field) +                                          \
     (index) * sizeof(((CPUX86State *)0)->field[0]))

/* What is known of a host loop from the last time that it was entered. A block
 * that is such a loop begins with a record of its own. */
#define X86_LOOP_RECORDS 64
typedef struct X86LoopRecord {
    const struct TranslationBlock *tb;
    /* The window: accesses that begin at START to START + LIMIT are at HOST and
     * behind it. It holds for this kind of access, X86LoopAccess, as long as
     * the TLB does not change. */
    target_ulong start, limit;
    uintptr_t host;
    size_t tlb_changes;
    uint32_t access;
    /* Trips that are left to the block from now on, because entering the loop
     * costs more than it gains when it leaves each window after a few trips;
     * and how many they were the last time. */
    uint32_t waits, last_waits;
    unsigned short_visits; /* how often in turn it was a few */
    uint64_t trips;        /* that the loop had to go when it was entered */
    /* The offset that its last trip was checked with. It is above the limit
     * if the loop has left the window, and not if it came to its end. */
    uint64_t checked;
    bool down; /* The last window that it left, it left at its start. */
} X86LoopRecord;

/**
 * X86CPU:
 * @env: #CPUX86State
 * @migratable: If set, only migratable flags will be accepted when "enforce"
 * mode is used, and only migratable flags will be included in the "host"
 * CPU model.
 *
 * An x86 CPU.
 */
struct X86CPU {
    /*< private >*/
    CPUState parent_obj;
    /*< public >*/

    CPU_ENV_PADDING;
    CPUNegativeOffsetState neg;
    CPUX86State env;
    X86StepEntry step_cache[X86_STEP_CACHE_SIZE];
    X86ScalarInsn step_insn; /* one that the cache does not take */
    X86ShortBlock short_blocks[X86_SHORT_CACHE_SIZE];
    uint64_t loop_trips; /* Distance in, budgeted whole iterations out. */
    uint32_t loop_carry; /* Incoming CF when no body operation defines it. */

    uint64_t ucode_rev;

    bool check_cpuid;
    bool enforce_cpuid;
    /*
     * Force features to be enabled even if the host doesn't support them.
     * This is dangerous and should be done only for testing CPUID
     * compatibility.
     */
    bool force_features;
    bool expose_kvm;
    bool expose_tcg;
    bool migratable;
    bool migrate_smi_count;
    bool max_features; /* Enable all supported features automatically */
    uint32_t apic_id;

    /* Enables publishing of TSC increment and Local APIC bus frequencies to
     * the guest OS in CPUID page 0x40000010, the same way that VMWare does. */
    bool vmware_cpuid_freq;

    /* if true the CPUID code directly forward host cache leaves to the guest */
    bool cache_info_passthrough;

    /* if true the CPUID code directly forwards
     * host monitor/mwait leaves to the guest */
    struct {
        uint32_t eax;
        uint32_t ebx;
        uint32_t ecx;
        uint32_t edx;
    } mwait;

    /* Features that were filtered out because of missing host capabilities */
    FeatureWordArray filtered_features;

    /* Enable PMU CPUID bits. This can't be enabled by default yet because
     * it doesn't have ABI stability guarantees, as it passes all PMU CPUID
     * bits returned by GET_SUPPORTED_CPUID (that depend on host CPU and kernel
     * capabilities) directly to the guest.
     */
    bool enable_pmu;

    /* LMCE support can be enabled/disabled via cpu option 'lmce=on/off'. It is
     * disabled by default to avoid breaking migration between QEMU with
     * different LMCE configurations.
     */
    bool enable_lmce;

    /* Compatibility bits for old machine types.
     * If true present virtual l3 cache for VM, the vcpus in the same virtual
     * socket share an virtual l3 cache.
     */
    bool enable_l3_cache;

    /* Compatibility bits for old machine types.
     * If true present the old cache topology information
     */
    bool legacy_cache;

    /* Compatibility bits for old machine types: */
    bool enable_cpuid_0xb;

    /* Enable auto level-increase for all CPUID leaves */
    bool full_cpuid_auto_level;

    /* Enable auto level-increase for Intel Processor Trace leave */
    bool intel_pt_auto_level;

    /* if true fill the top bits of the MTRR_PHYSMASKn variable range */
    bool fill_mtrr_mask;

    /* if true override the phys_bits value with a value read from the host */
    bool host_phys_bits;

    /* if set, limit maximum value for phys_bits when host_phys_bits is true */
    uint8_t host_phys_bits_limit;

    /* Number of physical address bits supported */
    uint32_t phys_bits;

#if 0
    /* in order to simplify APIC support, we leave this pointer to the
       user */
    struct DeviceState *apic_state;
    struct MemoryRegion *cpu_as_root, *cpu_as_mem, *smram;
#endif

    int32_t node_id; /* NUMA node this CPU belongs to */
    int32_t socket_id;
    int32_t die_id;
    int32_t core_id;
    int32_t thread_id;

    int32_t hv_max_vps;

    struct X86CPUClass cc;

    /* The last ones, which a new CPU does not clear: tcg_out_tb_prefix does. */
    X86LoopRecord loops[X86_LOOP_RECORDS];
};

#define X86_CPU(obj) ((X86CPU *)obj)
#define X86_CPU_CLASS(klass) ((X86CPUClass *)klass)
#define X86_CPU_GET_CLASS(obj) (&((X86CPU *)obj)->cc)

/**
 * x86_cpu_do_interrupt:
 * @cpu: vCPU the interrupt is to be handled by.
 */
void x86_cpu_do_interrupt(CPUState *cpu);
bool x86_cpu_exec_interrupt(CPUState *cpu, int int_req);
int x86_cpu_pending_interrupt(CPUState *cs, int interrupt_request);
void x86_cpu_do_unaligned_access(CPUState *cs, vaddr addr,
                                 MMUAccessType access_type, int mmu_idx,
                                 uintptr_t retaddr);

void x86_cpu_get_memory_mapping(CPUState *cpu, MemoryMappingList *list);

hwaddr x86_cpu_get_phys_page_attrs_debug(CPUState *cpu, vaddr addr,
                                         MemTxAttrs *attrs);

/* The eight AMX tiles are 8 KiB, and almost no guest touches them. While
 * XINUSE says that they are in their initial state nobody looks at what is in
 * XTILEDATA: a new engine has not even cleared it, and a context leaves it
 * out. This comes before the tiles are configured, which lets instructions
 * read them, and before an image of them is stored. */
static inline void x86_clear_unused_tiles(CPUX86State *env)
{
    if (!(env->xstate_bv & XSTATE_XTILE_DATA_MASK)) {
        memset(env->xtiledata, 0, sizeof(env->xtiledata));
    }
}

static inline void x86_prepare_exec_flags(CPUX86State *env)
{
    /* Reset and register writes initialize both DF and the lazy CCs.
     * A context saved in a callback can have a newer direction in env->df
     * than in the packed flags. Keep both live across re-entry. */
    env->eflags &= ~(DF_MASK | CC_O | CC_S | CC_Z | CC_A | CC_P | CC_C);
}

void x86_cpu_exec_enter(CPUState *cpu);

int cpu_x86_support_mca_broadcast(CPUX86State *env);

int cpu_get_pic_interrupt(CPUX86State *s);
/* MSDOS compatibility mode FPU exception support */
void x86_register_ferr_irq(qemu_irq irq);
void cpu_set_ignne(CPUX86State *env);

/* mpx_helper.c */
void cpu_sync_bndcs_hflags(CPUX86State *env);

/* this function must always be used to load data in the segment
   cache: it synchronizes the hflags with the segment cache values */
static inline void x86_seg_bounds_set(X86SegBounds *bounds, bool allowed,
                                      uint64_t lo, uint64_t hi)
{
    if (allowed && lo <= hi) {
        const uint32_t span = hi - lo;

        bounds->bias = 0 - lo;
        bounds->span = span;
        bounds->starts[0] = span;
        bounds->starts[1] = span >= 3 ? span - 2 : 0;
        bounds->starts[2] = span >= 7 ? span - 6 : 0;
    } else {
        bounds->bias = 0 - (1ULL << 33);
        bounds->span = 0;
        bounds->starts[0] = 0;
        bounds->starts[1] = 0;
        bounds->starts[2] = 0;
    }
}

/* Works out the bounds of a segment from the limit and the flags of its
 * cache. */
static inline void x86_seg_bounds_of(X86SegBounds bounds[X86_SEG_BOUNDS],
                                     uint32_t limit, uint32_t flags)
{
    uint64_t lo = 0, hi = limit;
    bool read, write;

    if (!(flags & DESC_P_MASK)) {
        /* nothing loaded, or emptied by a return to an outer level */
        read = write = false;
    } else if (flags & DESC_CS_MASK) {
        read = (flags & DESC_R_MASK) != 0;
        write = false;
    } else {
        read = true;
        write = (flags & DESC_W_MASK) != 0;
        if (flags & DESC_E_MASK) {
            lo = (uint64_t)limit + 1;
            hi = (flags & DESC_B_MASK) ? 0xffffffffu : 0xffffu;
        }
    }
    /* A writable data segment that grows upwards has the same three: the
     * common case is worked out once. */
    x86_seg_bounds_set(&bounds[X86_SEG_READ], read, lo, hi);
    if (write) {
        bounds[X86_SEG_WRITE] = bounds[X86_SEG_READ];
    } else {
        x86_seg_bounds_set(&bounds[X86_SEG_WRITE], false, lo, hi);
    }
    if (read && lo == 0) {
        bounds[X86_SEG_REAL] = bounds[X86_SEG_READ];
    } else {
        x86_seg_bounds_set(&bounds[X86_SEG_REAL], true, 0, limit);
    }
}

/* Works out the bounds of a segment register from its cache. */
static inline void x86_seg_bounds_update(CPUX86State *env, int seg_reg)
{
    x86_seg_bounds_of(env->seg_bounds[seg_reg], env->segs[seg_reg].limit,
                      env->segs[seg_reg].flags);
}

/* Whether protected-mode code must treat DS, ES or SS as more than nothing:
 * a base to add, or bounds an access could leave. With all three flat the
 * translator adds no base and checks nothing for them. */
static inline bool x86_segments_not_flat(CPUX86State *env)
{
    static const int segs[3] = {R_DS, R_ES, R_SS};
    int i;

    if ((env->segs[R_DS].base | env->segs[R_ES].base |
         env->segs[R_SS].base) != 0) {
        return true;
    }
    for (i = 0; i < 3; i++) {
        const X86SegBounds *bounds = env->seg_bounds[segs[i]];

        if (bounds[X86_SEG_READ].bias != 0 ||
            bounds[X86_SEG_READ].span != 0xffffffffu ||
            bounds[X86_SEG_WRITE].bias != 0 ||
            bounds[X86_SEG_WRITE].span != 0xffffffffu) {
            return true;
        }
    }
    return false;
}

/*
 * What CS says about the code that is fetched through it, in one word: the
 * base in the lower half, and the complement of the limit in the upper one.
 * It is 0 for a flat segment, and in 64-bit code, for which neither counts.
 * The key of a block has this word as its cs_base.
 */
static inline target_ulong x86_cs_key(const CPUX86State *env)
{
    const SegmentCache *cs = &env->segs[R_CS];

    if (env->hflags & HF_CS64_MASK) {
        return 0;
    }
    return (uint32_t)cs->base | (uint64_t)~cs->limit << 32;
}

/* The last offset that code is fetched from. */
static inline uint32_t x86_code_limit(target_ulong key)
{
    return ~(uint32_t)(key >> 32);
}

/* The offset in the code segment of the linear address PC. Outside 64-bit
 * code both have 32 bits, and base and offset add up around the end. */
static inline target_ulong x86_code_offset(target_ulong pc, target_ulong key)
{
    return key ? (uint32_t)(pc - key) : pc;
}

/* The linear address of the instruction pointer. */
static inline target_ulong x86_code_address(const CPUX86State *env)
{
    const target_ulong key = env->cs_key;

    if (unlikely(key)) {
#ifdef __GNUC__
        /* This keeps it a jump. With a conditional move the address of flat
         * code would wait for the key at every look-up of a block. */
        __asm__ volatile("");
#endif
        return (uint32_t)(key + env->eip);
    }
    return env->eip;
}

/* Whether the segment ends in front of PC, so that no code begins there. */
static inline bool x86_code_ends(target_ulong pc, target_ulong key)
{
    return unlikely(key) && x86_code_offset(pc, key) > x86_code_limit(key);
}

/* A far transfer in real-address and virtual-8086 mode gives CS a new
 * selector and base. The limit stays as it is. */
static inline void x86_load_real_cs(CPUX86State *env, uint16_t selector)
{
    env->segs[R_CS].selector = selector;
    env->segs[R_CS].base = selector << 4;
    /* From the limit, and not from what the word has in its upper half: then
     * the compiler would store the lower half alone, and the look-up of the
     * next block, which reads the whole word, would wait for that store. */
    env->cs_key = (uint64_t)~env->segs[R_CS].limit << 32 | selector << 4;
}

/* The flat data segment with which a 32-bit and a 64-bit engine begin, with
 * the null selector and no descriptor for it. */
#define X86_FLAT_DATA_LIMIT 0xffffffffu
#define X86_FLAT_DATA_FLAGS (DESC_G_MASK | DESC_B_MASK | DESC_P_MASK | \
                             DESC_S_MASK | DESC_W_MASK | DESC_A_MASK)

/* SYNC_BNDCS false leaves the MPX flags, which read the CPU model, to the
 * caller: a context's copy of the state has no model. */
static inline void x86_load_seg_cache_state(CPUX86State *env, int seg_reg,
                                            unsigned int selector,
                                            target_ulong base,
                                            unsigned int limit,
                                            unsigned int flags,
                                            bool sync_bndcs)
{
    SegmentCache *sc;
    unsigned int new_hflags;

    sc = &env->segs[seg_reg];
    sc->selector = selector;
    sc->base = base;
    sc->limit = limit;
    sc->flags = flags;
    x86_seg_bounds_update(env, seg_reg);

    /* update the hidden flags */
    {
        if (seg_reg == R_CS) {
#ifdef TARGET_X86_64
            if ((env->hflags & HF_LMA_MASK) && (flags & DESC_L_MASK)) {
                /* long mode */
                env->hflags |= HF_CS32_MASK | HF_SS32_MASK | HF_CS64_MASK;
                env->hflags &= ~(HF_ADDSEG_MASK);
            } else
#endif
            {
                /* legacy / compatibility case */
                new_hflags = (env->segs[R_CS].flags & DESC_B_MASK)
                    >> (DESC_B_SHIFT - HF_CS32_SHIFT);
                env->hflags = (env->hflags & ~(HF_CS32_MASK | HF_CS64_MASK)) |
                    new_hflags;
            }
            env->cs_key = x86_cs_key(env);
        }
        if (seg_reg == R_SS) {
            int cpl = (flags >> DESC_DPL_SHIFT) & 3;
#if HF_CPL_MASK != 3
#error HF_CPL_MASK is hardcoded
#endif
            env->hflags = (env->hflags & ~HF_CPL_MASK) | cpl;
            /* Possibly switch between BNDCFGS and BNDCFGU */
            if (sync_bndcs) {
                cpu_sync_bndcs_hflags(env);
            }
        }
        new_hflags = (env->segs[R_SS].flags & DESC_B_MASK)
            >> (DESC_B_SHIFT - HF_SS32_SHIFT);
        if (env->hflags & HF_CS64_MASK) {
            /* zero base assumed for DS, ES and SS in long mode */
        } else if (!(env->cr[0] & CR0_PE_MASK) ||
                   (env->eflags & VM_MASK) ||
                   !(env->hflags & HF_CS32_MASK)) {
            /* XXX: try to avoid this test. The problem comes from the
               fact that is real mode or vm86 mode we only modify the
               'base' and 'selector' fields of the segment cache to go
               faster. A solution may be to force addseg to one in
               translate-i386.c. */
            new_hflags |= HF_ADDSEG_MASK;
        } else {
            new_hflags |= x86_segments_not_flat(env) << HF_ADDSEG_SHIFT;
        }
        env->hflags = (env->hflags &
                       ~(HF_SS32_MASK | HF_ADDSEG_MASK)) | new_hflags;
    }
}

static inline void cpu_x86_load_seg_cache(CPUX86State *env,
                                          int seg_reg, unsigned int selector,
                                          target_ulong base,
                                          unsigned int limit,
                                          unsigned int flags)
{
    x86_load_seg_cache_state(env, seg_reg, selector, base, limit, flags, true);
}

static inline void cpu_x86_load_seg_cache_sipi(X86CPU *cpu,
                                               uint8_t sipi_vector)
{
    CPUState *cs = CPU(cpu);
    CPUX86State *env = &cpu->env;

    env->eip = 0;
    cpu_x86_load_seg_cache(env, R_CS, sipi_vector << 8,
                           sipi_vector << 12,
                           env->segs[R_CS].limit,
                           env->segs[R_CS].flags);
    cs->halted = 0;
}

int cpu_x86_get_descr_debug(CPUX86State *env, unsigned int selector,
                            target_ulong *base, unsigned int *limit,
                            unsigned int *flags);

/* op_helper.c */
/* used for debug or cpu save/restore */

/* cpu-exec.c */
/* the following helpers are only usable in user mode simulation as
   they can trigger unexpected exceptions */
void cpu_x86_load_seg(CPUX86State *s, int seg_reg, int selector);
void cpu_x86_fsave(CPUX86State *s, target_ulong ptr, int data32);
void cpu_x86_frstor(CPUX86State *s, target_ulong ptr, int data32);
void cpu_x86_fxsave(CPUX86State *s, target_ulong ptr);
void cpu_x86_fxrstor(CPUX86State *s, target_ulong ptr);

/* you can call this signal handler from your SIGBUS and SIGSEGV
   signal handlers to inform the virtual CPU of exceptions. non zero
   is returned if the signal was handled by the virtual CPU.  */
int cpu_x86_signal_handler(int host_signum, void *pinfo,
                           void *puc);

/* cpu.c */
void cpu_x86_cpuid(CPUX86State *env, uint32_t index, uint32_t count,
                   uint32_t *eax, uint32_t *ebx,
                   uint32_t *ecx, uint32_t *edx);
void cpu_clear_apic_feature(CPUX86State *env);
void host_cpuid(uint32_t function, uint32_t count,
                uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx);
void host_vendor_fms(char *vendor, int *family, int *model, int *stepping);

/* helper.c */
bool x86_cpu_tlb_fill(CPUState *cs, vaddr address, int size,
                      MMUAccessType access_type, int mmu_idx,
                      bool probe, uintptr_t retaddr);
/* cputlb.c: a page that the interpreter finds in the victim table often */
CPUTLBEntry *x86_part_peeked(CPUX86State *env, int mmu_idx, target_ulong page,
                             size_t vidx);
void x86_cpu_set_a20(X86CPU *cpu, int a20_state);

/* translate-all.c */
bool x86_insn_stack_operand(CPUState *cpu, uintptr_t host_pc);

static inline int x86_asidx_from_attrs(CPUState *cs, MemTxAttrs attrs)
{
    return !!attrs.secure;
}

static inline AddressSpace *cpu_addressspace(CPUState *cs, MemTxAttrs attrs)
{
    return cpu_get_address_space(cs, cpu_asidx_from_attrs(cs, attrs));
}

uint8_t x86_ldub_phys(CPUState *cs, hwaddr addr);
uint32_t x86_lduw_phys(CPUState *cs, hwaddr addr);
uint32_t x86_ldl_phys(CPUState *cs, hwaddr addr);
uint64_t x86_ldq_phys(CPUState *cs, hwaddr addr);
void x86_stb_phys(CPUState *cs, hwaddr addr, uint8_t val);
void x86_stl_phys_notdirty(CPUState *cs, hwaddr addr, uint32_t val);
void x86_stw_phys(CPUState *cs, hwaddr addr, uint32_t val);
void x86_stl_phys(CPUState *cs, hwaddr addr, uint32_t val);
void x86_stq_phys(CPUState *cs, hwaddr addr, uint64_t val);

void breakpoint_handler(CPUState *cs);

/* will be suppressed */
void cpu_x86_update_cr0(CPUX86State *env, uint32_t new_cr0);
void cpu_x86_update_cr3(CPUX86State *env, target_ulong new_cr3);
void cpu_x86_update_cr4(CPUX86State *env, uint32_t new_cr4);
/* The end of an instruction that does not come to the end of its block: what
 * holds for one instruction is over, the resume flag and the delay that STI
 * or a load of SS has begun. */
static inline void cpu_x86_end_instruction(CPUX86State *env)
{
    /* A store of one byte of these words would hold up the load of the whole
     * word that looks the next block up. */
    if (unlikely(env->hflags & HF_INHIBIT_IRQ_MASK)) {
        env->hflags &= ~HF_INHIBIT_IRQ_MASK;
    }
    if (unlikely(env->eflags & RF_MASK)) {
        env->eflags &= ~RF_MASK;
    }
}

/* What a debug register holds after a write: some bits of DR6 and of DR7
 * read as 1 whatever is written, others as 0. */
static inline target_ulong x86_dr_fixed_bits(int reg, target_ulong value)
{
    switch (reg) {
    case 6:
        return ((uint32_t)value | DR6_FIXED_1) & ~DR6_FIXED_0;
    case 7:
        return ((uint32_t)value | DR7_FIXED_1) & ~DR7_FIXED_0;
    default:
        return value;
    }
}
/* Bit 11 of DR7 reads as 0, too, on AMD's processors; Intel's hold it, also
 * those without RTM. Not for the state of a context, which has no model. */
static inline target_ulong x86_dr_value(CPUX86State *env, int reg,
                                        target_ulong value)
{
    if (reg == 7 && !IS_INTEL_CPU(env)) {
        value &= ~DR7_RTM;
    }
    return x86_dr_fixed_bits(reg, value);
}
void cpu_x86_update_dr7(CPUX86State *env, uint32_t new_dr7);
void cpu_x86_drop_breakpoints(CPUX86State *env);
void cpu_x86_arm_breakpoints(CPUX86State *env);
void cpu_x86_write_dr(CPUX86State *env, int reg, target_ulong value);

/* hw/pc.c */
uint64_t cpu_get_tsc(CPUX86State *env);

/* XXX: This value should match the one returned by CPUID
 * and in exec.c */
# if defined(TARGET_X86_64)
# define TCG_PHYS_ADDR_BITS 40
# else
# define TCG_PHYS_ADDR_BITS 36
# endif

#define X86_CPU_TYPE_SUFFIX "-" TYPE_X86_CPU
#define X86_CPU_TYPE_NAME(name) (name X86_CPU_TYPE_SUFFIX)
#define CPU_RESOLVING_TYPE TYPE_X86_CPU

#ifdef TARGET_X86_64
#define TARGET_DEFAULT_CPU_TYPE X86_CPU_TYPE_NAME("qemu64")
#else
#define TARGET_DEFAULT_CPU_TYPE X86_CPU_TYPE_NAME("qemu32")
#endif

#define cpu_signal_handler cpu_x86_signal_handler

/* MMU modes definitions */
#define MMU_KSMAP_IDX   0
#define MMU_USER_IDX    1
#define MMU_KNOSMAP_IDX 2
static inline int cpu_mmu_index(CPUX86State *env, bool ifetch)
{
    return (env->hflags & HF_CPL_MASK) == 3 ? MMU_USER_IDX :
        (!(env->hflags & HF_SMAP_MASK) || (env->eflags & AC_MASK))
        ? MMU_KNOSMAP_IDX : MMU_KSMAP_IDX;
}

/* Whether a value is an address in canonical form for the paging in use:
 * what a far branch target or the operand of WRFSBASE and WRGSBASE has to
 * be in long mode. */
static inline bool x86_canonical_value(CPUX86State *env, uint64_t value)
{
    int shift = (env->cr[4] & CR4_LA57_MASK) ? 56 : 47;
    int64_t sext = (int64_t)value >> shift;

    return sext == 0 || sext == -1;
}

/* The width of the widest linear address that the processor has, whichever
 * paging is in use. */
static inline int x86_cpu_address_bits(CPUX86State *env)
{
    return (env->features[FEAT_7_0_ECX] & CPUID_7_0_ECX_LA57) ? 57 : 48;
}

/* The same for that address: what WRMSR and the loads of a system table or a
 * system segment check. */
static inline bool x86_cpu_canonical_value(CPUX86State *env, uint64_t value)
{
    int64_t sext = (int64_t)value >> (x86_cpu_address_bits(env) - 1);

    return sext == 0 || sext == -1;
}

static inline int cpu_mmu_index_kernel(CPUX86State *env)
{
    return !(env->hflags & HF_SMAP_MASK) ? MMU_KNOSMAP_IDX :
        ((env->hflags & HF_CPL_MASK) < 3 && (env->eflags & AC_MASK))
        ? MMU_KNOSMAP_IDX : MMU_KSMAP_IDX;
}

#define CC_DST  (env->cc_dst)
#define CC_SRC  (env->cc_src)
#define CC_SRC2 (env->cc_src2)
#define CC_OP   (env->cc_op)

/* n must be a constant to be efficient */
static inline target_long lshift(target_long x, int n)
{
    if (n >= 0) {
        return x << n;
    } else {
        return x >> (-n);
    }
}

/* float macros */
#define FT0    (env->ft0)
#define ST0    (env->fpregs[env->fpstt].d)
#define ST(n)  (env->fpregs[(env->fpstt + (n)) & 7].d)
#define ST1    ST(1)

/* translate.c */
void tcg_x86_init(struct uc_struct *uc);

typedef CPUX86State CPUArchState;
typedef X86CPU ArchCPU;

#include "exec/cpu-all.h"

/* Whether a value is the physical address of a page: what AMD's processors
 * ask of the addresses of a control block and of the host's save area. */
static inline bool x86_physical_page(CPUX86State *env, uint64_t value)
{
    return !(value & 0xfff) && !(value >> env_archcpu(env)->phys_bits);
}

#include "svm.h"

static inline void cpu_get_tb_cpu_state(CPUX86State *env, target_ulong *pc,
                                        target_ulong *cs_base, uint32_t *flags)
{
    *cs_base = env->cs_key;
    *pc = x86_code_address(env);
    *flags = env->hflags |
        (env->eflags & (IOPL_MASK | TF_MASK | RF_MASK | VM_MASK | AC_MASK));
}

void do_cpu_init(X86CPU *cpu);
void do_cpu_sipi(X86CPU *cpu);

/* excp_helper.c */
void QEMU_NORETURN raise_exception(CPUX86State *env, int exception_index);
void QEMU_NORETURN raise_exception_ra(CPUX86State *env, int exception_index,
                                      uintptr_t retaddr);
void QEMU_NORETURN raise_exception_err(CPUX86State *env, int exception_index,
                                       int error_code);
void QEMU_NORETURN raise_exception_err_ra(CPUX86State *env, int exception_index,
                                          int error_code, uintptr_t retaddr);
void QEMU_NORETURN raise_interrupt(CPUX86State *nenv, int intno, int is_int,
                                   int error_code, int next_eip_addend);

/* cc_helper.c */
extern const uint8_t parity_table[256];
uint32_t cpu_cc_compute_all(CPUX86State *env1, int op);

static inline uint32_t cpu_compute_eflags(CPUX86State *env)
{
    return (env->eflags & ~(CC_O | CC_S | CC_Z | CC_A | CC_P | CC_C | DF_MASK)) | cpu_cc_compute_all(env, CC_OP) | (env->df & DF_MASK);
}

/* NOTE: the translator must set DisasContext.cc_op to CC_OP_EFLAGS
 * after generating a call to a helper that uses this.
 */
static inline void cpu_load_eflags(CPUX86State *env, int eflags,
                                   int update_mask)
{
    CC_SRC = eflags & (CC_O | CC_S | CC_Z | CC_A | CC_P | CC_C);
    CC_OP = CC_OP_EFLAGS;
    env->df = 1 - (2 * ((eflags >> 10) & 1));
    env->eflags = (env->eflags & ~update_mask) |
        (eflags & update_mask) | 0x2;
}

/* load efer and update the corresponding hflags. XXX: do consistency
   checks with cpuid bits? */
static inline void cpu_load_efer(CPUX86State *env, uint64_t val)
{
    env->efer = val;
    env->hflags &= ~(HF_LMA_MASK | HF_SVME_MASK);
    if (env->efer & MSR_EFER_LMA) {
        env->hflags |= HF_LMA_MASK;
    }
    if (env->efer & MSR_EFER_SVME) {
        env->hflags |= HF_SVME_MASK;
    }
}

static inline MemTxAttrs cpu_get_mem_attrs(CPUX86State *env)
{
    if ((env->hflags & HF_SMM_MASK) != 0)
        return ((MemTxAttrs) { .secure = true });
    else
        return ((MemTxAttrs) { .secure = false });
}

static inline int32_t x86_get_a20_mask(CPUX86State *env)
{
    if (env->hflags & HF_SMM_MASK) {
        return -1;
    } else {
        return env->a20_mask;
    }
}

static inline bool cpu_has_vmx(CPUX86State *env)
{
    return env->features[FEAT_1_ECX] & CPUID_EXT_VMX;
}

/*
 * In order for a vCPU to enter VMX operation it must have CR4.VMXE set.
 * Since it was set, CR4.VMXE must remain set as long as vCPU is in
 * VMX operation. This is because CR4.VMXE is one of the bits set
 * in MSR_IA32_VMX_CR4_FIXED1.
 *
 * There is one exception to above statement when vCPU enters SMM mode.
 * When a vCPU enters SMM mode, it temporarily exit VMX operation and
 * may also reset CR4.VMXE during execution in SMM mode.
 * When vCPU exits SMM mode, vCPU state is restored to be in VMX operation
 * and CR4.VMXE is restored to it's original value of being set.
 *
 * Therefore, when vCPU is not in SMM mode, we can infer whether
 * VMX is being used by examining CR4.VMXE. Otherwise, we cannot
 * know for certain.
 */
static inline bool cpu_vmx_maybe_enabled(CPUX86State *env)
{
    return cpu_has_vmx(env) &&
           ((env->cr[4] & CR4_VMXE_MASK) || (env->hflags & HF_SMM_MASK));
}

/* cputlb.c: what translated code calls for a vector in memory */
void x86_ld_vec_slow(CPUX86State *env, target_ulong addr, uint64_t vec,
                     uint32_t oi, uintptr_t ra);
void x86_st_vec_slow(CPUX86State *env, target_ulong addr, uint64_t vec,
                     uint32_t oi, uintptr_t ra);

/* fpu_helper.c */
void update_fp_status(CPUX86State *env);
/* MXCSR after a reset, and the host's while translated code runs */
#define X86_MXCSR_RESET 0x1f80

/*
 * The helpers of SSE instructions. One reads and writes D, or it writes the
 * flags of a comparison into CC_SRC. One with an immediate byte finds behind D
 * what the destination holds.
 */
typedef void X86SSEModel(CPUX86State *env, ZMMReg *d, ZMMReg *s);
typedef void X86SSEModelImm(CPUX86State *env, ZMMReg *d, ZMMReg *s,
                            uint32_t imm);
typedef int32_t X86SSEModel32(CPUX86State *env, ZMMReg *s);
typedef int64_t X86SSEModel64(CPUX86State *env, ZMMReg *s);
void x86_sse_news(CPUX86State *env, uint64_t operands, const void *model);
uint64_t x86_sse_news_value(CPUX86State *env, uint64_t operands,
                            const void *model);
void update_mxcsr_status(CPUX86State *env);
void update_mxcsr_from_sse_status(CPUX86State *env);
void x86_raise_simd_exceptions(CPUX86State *env, uint32_t raised,
                               uintptr_t ra);
void x86_update_x87_exceptions(CPUX86State *env);
/* The standard-format size of the XSAVE area the features in MASK span. */
uint32_t xsave_area_size(uint64_t mask);
/* Where state component I lies in the standard format, for the components
 * after the header; false for x87, SSE and those the engine does not save. */
bool x86_xsave_component_area(int i, uint32_t *offset, uint32_t *size);

static inline void cpu_set_mxcsr(CPUX86State *env, uint32_t mxcsr)
{
    env->mxcsr = mxcsr;
    update_mxcsr_status(env);
}

/* The processor keeps bits 0-5 and 8-12 of a control word it loads:
 * reserved bit 6 reads as 1 and bits 7 and 13-15 as 0. Every way to set
 * the control word comes here, a register write through the API too. */
static inline void cpu_set_fpuc(CPUX86State *env, uint16_t fpuc)
{
     fpuc = (fpuc & 0x1f3f) | 0x40;
     env->fpuc = fpuc;
     /* Only with an exception unmasked can one cancel an instruction:
      * translated code checks for that under HF_X87_EXC alone. */
     if ((fpuc & 0x3f) != 0x3f) {
         env->hflags |= HF_X87_EXC_MASK;
     } else {
         env->hflags &= ~HF_X87_EXC_MASK;
         env->fpu_cancel = false;
     }
     update_fp_status(env);
     x86_update_x87_exceptions(env);
}

/* The full tag word names physical x87 registers, independent of TOP.
 * A normal finite value requires the explicit integer bit. */
static inline uint16_t x86_fpu_tag_word(const CPUX86State *env)
{
    unsigned word = 0;
    uint64_t empty;

    memcpy(&empty, env->fptags, sizeof(empty));
    if (empty == UINT64_C(0x0101010101010101)) {
        return UINT16_MAX;
    }
    for (unsigned i = 0; i < 8; ++i) {
        unsigned tag = 3; /* empty */

        if (!env->fptags[i]) {
            unsigned exp = env->fpregs[i].d.high & 0x7fff;
            uint64_t mant = env->fpregs[i].d.low;

            if ((exp | mant) == 0) {
                tag = 1; /* zero */
            } else {
                tag = exp - 1 < 0x7ffe && (mant >> 63) ? 0 : 2;
            }
        }
        word |= tag << (2 * i);
    }
    return word;
}

/* Only emptiness is stored. Classify nonempty values on read. */
static inline void x86_set_fpu_tag_word(CPUX86State *env, uint16_t word)
{
    for (unsigned i = 0; i < 8; ++i) {
        env->fptags[i] = ((word >> (2 * i)) & 3) == 3;
    }
}

/* mem_helper.c */
void helper_lock_init(void);

/* svm_helper.c */
void cpu_svm_check_intercept_param(CPUX86State *env1, uint32_t type,
                                   uint64_t param, uintptr_t retaddr);
void QEMU_NORETURN cpu_vmexit(CPUX86State *nenv, uint32_t exit_code,
                              uint64_t exit_info_1, uintptr_t retaddr);
void do_vmexit(CPUX86State *env, uint32_t exit_code, uint64_t exit_info_1);

/* seg_helper.c */
void do_interrupt_x86_hardirq(CPUX86State *env, int intno, int is_hw);

/* smm_helper.c */
void do_smm_enter(X86CPU *cpu);

/* Special values for X86CPUVersion: */

/* Resolve to latest CPU version */
#define CPU_VERSION_LATEST -1

/*
 * Resolve to version defined by current machine type.
 * See x86_cpu_set_default_version()
 */
#define CPU_VERSION_AUTO   -2

/* Don't resolve to any versioned CPU models, like old QEMU versions */
#define CPU_VERSION_LEGACY  0

typedef int X86CPUVersion;

/*
 * Set default CPU model version for CPU models having
 * version == CPU_VERSION_AUTO.
 */
void x86_cpu_set_default_version(X86CPUVersion version);

/* Return name of 32-bit register, from a R_* constant */
const char *get_register_name_32(unsigned int reg);

#define APIC_DEFAULT_ADDRESS 0xfee00000
#define APIC_SPACE_SIZE      0x100000

/* cpu.c */
bool cpu_is_bsp(X86CPU *cpu);

void x86_cpu_xrstor_all_areas(X86CPU *cpu, const X86XSaveArea *buf);
void x86_cpu_xsave_all_areas(X86CPU *cpu, X86XSaveArea *buf);
void x86_update_hflags(CPUX86State* env);

int uc_check_cpu_x86_load_seg(CPUX86State *env, int seg_reg, int sel);
X86CPU *cpu_x86_init(struct uc_struct *uc);

#endif /* I386_CPU_H */
