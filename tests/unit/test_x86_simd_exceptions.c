/* Modified by NeverD contributors, 2026-12-31:
 * pack YMM words, XMM lanes and guest memory in their API formats. */
/* Original SIMD floating-point exception regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

/* With an exception unmasked in MXCSR, an SSE or AVX instruction that
 * raises it writes no destination, register or memory, and raises #XM.
 * An unmasked IE, DE or ZE stops it before it computes, so MXCSR gets
 * only those of the three that any element raised; an unmasked OE, UE or
 * PE comes after every element is computed, and MXCSR gets all their
 * flags. With OE or UE unmasked the flags are those of an unbounded
 * exponent: an overflow reports inexact only for the rounding of its
 * significand, every tiny result reports underflow, and none is flushed
 * to zero. An instruction with an MMX operand still enters MMX state. */
typedef struct {
    uint8_t Index; /* 0xff: unused */
    uint64_t Value[4];
} YmmValue;

typedef struct {
    const char *Name;
    uint32_t Mxcsr;
    int Vector;
    uint32_t MxcsrAfter;
    YmmValue In[3];
    YmmValue Written;
    uint8_t Gpr; /* 0xff: none */
    uint64_t GprValue;
    uint64_t GprAfter;
    uint16_t Rflags;
    uint16_t RflagsAfter;
    uint16_t Status;
    uint16_t StatusAfter;
    uint8_t Tags;
    uint8_t TagsAfter;
    uint8_t Mmx; /* physical x87 register; 0xff: none */
    uint64_t MmxSignificand;
    uint16_t MmxExponent;
    uint64_t Stored[2];
    uint8_t Code[16];
} SimdCase;

#define UC_X86_SIMD_GROUP(...) __VA_ARGS__
static const SimdCase Cases[] = {
#define UC_X86_SIMD_EXC_CASE(Name, Mxcsr, Vector, MxcsrAfter, In, Written,  \
                             Gpr, Flags, X87, Stored, Code)                 \
    {#Name,                                                                 \
     Mxcsr,                                                                 \
     Vector,                                                                \
     MxcsrAfter,                                                            \
     {UC_X86_SIMD_GROUP In},                                                \
     UC_X86_SIMD_GROUP Written,                                             \
     UC_X86_SIMD_GROUP Gpr,                                                 \
     UC_X86_SIMD_GROUP Flags,                                               \
     UC_X86_SIMD_GROUP X87,                                                 \
     {UC_X86_SIMD_GROUP Stored},                                            \
     {UC_X86_SIMD_GROUP Code}},
#include "x86_simd_exceptions.def"
#undef UC_X86_SIMD_EXC_CASE
};

static const uint64_t CodePage = 0x70000000, Insn = 0x70000800;
static const uint64_t DataPage = 0x60001000, Stored = 0x60001100;
static const uint64_t ArithmeticFlags = 0xcd5;

typedef struct {
    int Count;
    uint32_t Vector;
} Interrupts;

static void on_interrupt(uc_engine *UC, uint32_t Vector, void *Data)
{
    Interrupts *Seen = Data;

    Seen->Count++;
    Seen->Vector = Vector;
    OK(uc_emu_stop(UC));
}

static void default_ymm(int Index, uint64_t Words[4])
{
    for (int K = 0; K < 4; K++) {
        int First = Index + 2 * K;
        uint32_t Low = 0x11111111u * (uint32_t)(First % 15 + 1);
        uint32_t High = 0x11111111u * (uint32_t)((First + 1) % 15 + 1);

        Words[K] = (uint64_t)High << 32 | Low;
    }
}

static void put_x87(uc_engine *UC, int Index, uint64_t Significand,
                    uint16_t Exponent)
{
    uint8_t Bytes[10];

    memcpy(Bytes, &Significand, 8);
    memcpy(Bytes + 8, &Exponent, 2);
    OK(uc_reg_write(UC, UC_X86_REG_FP0 + Index, Bytes));
}

static uint8_t abridged_tags(uc_engine *UC)
{
    uint16_t TagWord = 0;
    uint8_t Tags = 0;

    OK(uc_reg_read(UC, UC_X86_REG_FPTAG, &TagWord));
    for (int J = 0; J < 8; J++) {
        if (((TagWord >> (2 * J)) & 3) != 3) {
            Tags |= (uint8_t)(1 << J);
        }
    }
    return Tags;
}

static void RecordedCases(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const SimdCase *Case = &Cases[I];
        uint64_t Expected[16][4], Ymm[4], Data[2];
        uint8_t Fill[16];
        uint64_t Value, Rip = 0, Rflags = Case->Rflags;
        uint32_t Mxcsr = Case->Mxcsr;
        Interrupts Seen = {0};
        uc_engine *UC = NULL;
        uc_hook Hook;

        TEST_CASE(Case->Name);
        memset(Fill, 0xa5, sizeof(Fill));
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, CodePage, 0x1000, UC_PROT_ALL));
        OK(uc_mem_map(UC, DataPage, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Insn, Case->Code, sizeof(Case->Code)));
        OK(uc_mem_write(UC, Stored, Fill, sizeof(Fill)));
        for (int R = 0; R < 16; R++) {
            default_ymm(R, Expected[R]);
        }
        for (int K = 0; K < 3; K++) {
            if (Case->In[K].Index != 0xff) {
                memcpy(Expected[Case->In[K].Index], Case->In[K].Value, 32);
            }
        }
        for (int R = 0; R < 16; R++) {
            OK(uc_reg_write(UC, UC_X86_REG_YMM0 + R, Expected[R]));
        }
        for (int R = 0; R < 16; R++) {
            static const int Gprs[16] = {
                UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX,
                UC_X86_REG_RSP, UC_X86_REG_RBP, UC_X86_REG_RSI, UC_X86_REG_RDI,
                UC_X86_REG_R8,  UC_X86_REG_R9,  UC_X86_REG_R10, UC_X86_REG_R11,
                UC_X86_REG_R12, UC_X86_REG_R13, UC_X86_REG_R14, UC_X86_REG_R15};

            Value = R == 4 ? 0x6000c000 : DataPage + 8 * (uint64_t)R;
            if (R == Case->Gpr) {
                Value = Case->GprValue;
            }
            OK(uc_reg_write(UC, Gprs[R], &Value));
        }
        OK(uc_reg_write(UC, UC_X86_REG_RFLAGS, &Rflags));
        OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
        if (Case->Mmx != 0xff) {
            uint16_t Status = Case->Status, TagWord = 0;

            for (int J = 0; J < 8; J++) {
                if (!((Case->Tags >> J) & 1)) {
                    TagWord |= (uint16_t)(3 << (2 * J));
                }
            }
            OK(uc_reg_write(UC, UC_X86_REG_FPSW, &Status));
            OK(uc_reg_write(UC, UC_X86_REG_FPTAG, &TagWord));
            put_x87(UC, Case->Mmx, Case->MmxSignificand, Case->MmxExponent);
        }
        OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, on_interrupt, &Seen, 1, 0));
        /* one instruction: the bytes after it may be its memory operand */
        OK(uc_emu_start(UC, Insn, Insn + 16, 0, 1));

        if (Case->Vector < 0) {
            TEST_CHECK(Seen.Count == 0);
            TEST_MSG("raised vector %u", Seen.Vector);
        } else {
            OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
            TEST_CHECK(Seen.Count == 1 &&
                       Seen.Vector == (uint32_t)Case->Vector && Rip == Insn);
            TEST_MSG("raised %d vectors, the last %u, at %llx", Seen.Count,
                     Seen.Vector, (unsigned long long)Rip);
        }
        OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
        TEST_CHECK(Mxcsr == Case->MxcsrAfter);
        TEST_MSG("mxcsr %04x, expected %04x", Mxcsr, Case->MxcsrAfter);
        if (Case->Written.Index != 0xff) {
            memcpy(Expected[Case->Written.Index], Case->Written.Value, 32);
        }
        for (int R = 0; R < 16; R++) {
            OK(uc_reg_read(UC, UC_X86_REG_YMM0 + R, Ymm));
            TEST_CHECK(memcmp(Ymm, Expected[R], 32) == 0);
            TEST_MSG("ymm%d differs", R);
        }
        if (Case->Gpr != 0xff) {
            static const int Gprs[16] = {
                UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX,
                UC_X86_REG_RSP, UC_X86_REG_RBP, UC_X86_REG_RSI, UC_X86_REG_RDI,
                UC_X86_REG_R8,  UC_X86_REG_R9,  UC_X86_REG_R10, UC_X86_REG_R11,
                UC_X86_REG_R12, UC_X86_REG_R13, UC_X86_REG_R14, UC_X86_REG_R15};

            OK(uc_reg_read(UC, Gprs[Case->Gpr], &Value));
            TEST_CHECK(Value == Case->GprAfter);
            TEST_MSG("register %d is %llx, expected %llx", Case->Gpr,
                     (unsigned long long)Value,
                     (unsigned long long)Case->GprAfter);
        }
        Rflags = 0;
        OK(uc_reg_read(UC, UC_X86_REG_RFLAGS, &Rflags));
        TEST_CHECK((Rflags & ArithmeticFlags) ==
                   (Case->RflagsAfter & ArithmeticFlags));
        TEST_MSG("rflags %llx, expected %x", (unsigned long long)Rflags,
                 Case->RflagsAfter);
        OK(READ_VALUES(UC, Stored, Data, sizeof(Data)));
        TEST_CHECK(memcmp(Data, Case->Stored, sizeof(Data)) == 0);
        TEST_MSG("the stored bytes differ");
        if (Case->Mmx != 0xff) {
            uint16_t Status = 0, Exponent;
            uint8_t Bytes[10];
            uint64_t Significand;

            OK(uc_reg_read(UC, UC_X86_REG_FPSW, &Status));
            TEST_CHECK(Status == Case->StatusAfter &&
                       abridged_tags(UC) == Case->TagsAfter);
            TEST_MSG("x87 status %04x tags %02x, expected %04x %02x",
                     Status, abridged_tags(UC), Case->StatusAfter,
                     Case->TagsAfter);
            if (Case->Vector >= 0) {
                OK(uc_reg_read(UC, UC_X86_REG_FP0 + Case->Mmx, Bytes));
                memcpy(&Significand, Bytes, 8);
                memcpy(&Exponent, Bytes + 8, 2);
                TEST_CHECK(Significand == Case->MmxSignificand &&
                           Exponent == Case->MmxExponent);
                TEST_MSG("mm%d was written", Case->Mmx);
            }
        }
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

static const uint32_t SignalingNaN[4] = {0x7f800001, 0x3f800000, 0x3f800000,
                                         0x3f800000};
static const uint32_t Ones[4] = {0x3f800000, 0x3f800000, 0x3f800000,
                                 0x3f800000};
static const uint32_t Thirds[4] = {0x3eaaaaab, 0x3eaaaaab, 0x3eaaaaab,
                                   0x3eaaaaab};

/* Model is a CPU model, or -1 for the default. */
static uc_engine *open_with_code(int Model, const uint8_t *Code, size_t Size)
{
    uc_engine *UC = NULL;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    if (Model >= 0) {
        OK(uc_ctl_set_cpu_model(UC, Model));
    }
    OK(uc_mem_map(UC, CodePage, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, DataPage, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(UC, Insn, Code, Size));
    return UC;
}

/* Without CR4.OSXMMEXCPT an unmasked SIMD exception is an invalid opcode. */
static void InvalidOpcodeWithoutOsxmmexcpt(void)
{
    static const uint8_t Code[] = {0x0f, 0x58, 0xc1}; /* addps xmm0, xmm1 */
    uc_engine *UC = open_with_code(-1, Code, sizeof(Code));
    uint32_t Mxcsr = 0x1f00, Xmm0[4];
    uint64_t Cr4;

    OK(uc_reg_read(UC, UC_X86_REG_CR4, &Cr4));
    TEST_CHECK(Cr4 & (UINT64_C(1) << 10));
    Cr4 &= ~(UINT64_C(1) << 10);
    OK(uc_reg_write(UC, UC_X86_REG_CR4, &Cr4));
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM0, SignalingNaN));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM1, Ones));
    uc_assert_err(UC_ERR_INSN_INVALID,
                  uc_emu_start(UC, Insn, Insn + sizeof(Code), 0, 0));
    OK(READ_VECTOR(UC, UC_X86_REG_XMM0, Xmm0));
    TEST_CHECK(memcmp(Xmm0, SignalingNaN, sizeof(Xmm0)) == 0);
    OK(uc_close(UC));
}

/* MXCSR's masks decide how an SSE instruction is translated, so a change
 * takes effect at the next instruction, in the same block or the next
 * run. */
static void MasksTakeEffectAtOnce(void)
{
    /* ldmxcsr [rbx]; addps xmm0, xmm1; ldmxcsr [rbx + 4]; addps xmm2, xmm1 */
    static const uint8_t Code[] = {0x0f, 0xae, 0x13, 0x0f, 0x58, 0xc1, 0x0f,
                                   0xae, 0x53, 0x04, 0x0f, 0x58, 0xd1};
    static const uint32_t Controls[2] = {0x1f00, 0x1f80};
    uc_engine *UC = open_with_code(-1, Code, sizeof(Code));
    uint32_t Mxcsr = 0x1f80, Xmm[4];
    uint64_t Rbx = DataPage, Rip = 0;
    Interrupts Seen = {0};
    uc_hook Hook;

    OK(WRITE_VALUES(UC, DataPage, Controls, sizeof(Controls)));
    OK(uc_reg_write(UC, UC_X86_REG_RBX, &Rbx));
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM0, SignalingNaN));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM1, Ones));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM2, SignalingNaN));
    OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, on_interrupt, &Seen, 1, 0));
    OK(uc_emu_start(UC, Insn, Insn + sizeof(Code), 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
    OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(READ_VECTOR(UC, UC_X86_REG_XMM0, Xmm));
    TEST_CHECK(Seen.Count == 1 && Seen.Vector == 19 && Rip == Insn + 3);
    TEST_CHECK(Mxcsr == 0x1f01);
    TEST_CHECK(memcmp(Xmm, SignalingNaN, sizeof(Xmm)) == 0);

    /* Masked again by the second LDMXCSR, the second ADDPS completes. */
    Seen.Count = 0;
    OK(uc_emu_start(UC, Insn + 6, Insn + sizeof(Code), 0, 0));
    OK(READ_VECTOR(UC, UC_X86_REG_XMM2, Xmm));
    TEST_CHECK(Seen.Count == 0 && Xmm[0] == 0x7fc00001);

    /* A mask written between runs applies to code already translated. */
    Mxcsr = 0x1f00;
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM2, SignalingNaN));
    OK(uc_emu_start(UC, Insn + 10, Insn + sizeof(Code), 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
    TEST_CHECK(Seen.Count == 1 && Seen.Vector == 19 && Rip == Insn + 10);
    OK(uc_close(UC));
}

/* EMMS has no ModRM byte: at the end of a page it reads nothing from the
 * next one, which need not be mapped. */
static void EmmsAtPageEnd(void)
{
    static const uint8_t Code[] = {0x0f, 0x77};
    const uint64_t Emms = CodePage + 0x1000 - sizeof(Code);
    uc_engine *UC = NULL;
    uint32_t Mxcsr = 0x1f00;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, CodePage, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(UC, Emms, Code, sizeof(Code)));
    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(uc_emu_start(UC, Emms, Emms + sizeof(Code), 0, 0));
    OK(uc_close(UC));
}

/* The flags an EVEX instruction raises join those that earlier SSE
 * instructions left in MXCSR. */
static void EvexKeepsEarlierFlags(void)
{
    /* addps xmm3, xmm4; vrangeps xmm0, xmm1, xmm2, 0 */
    static const uint8_t Code[] = {0x0f, 0x58, 0xdc, 0x62, 0xf3,
                                   0x75, 0x08, 0x50, 0xc2, 0x00};
    uc_engine *UC =
        open_with_code(UC_CPU_X86_ICELAKE_SERVER, Code, sizeof(Code));
    uint32_t Mxcsr = 0x1f80;

    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM3, Ones));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM4, Thirds));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM1, SignalingNaN));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM2, Ones));
    OK(uc_emu_start(UC, Insn, Insn + sizeof(Code), 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
    TEST_CHECK(Mxcsr == 0x1fa1);
    TEST_MSG("mxcsr %04x, expected 1fa1", Mxcsr);
    OK(uc_close(UC));
}

/* An EVEX instruction that raises #XM after another one in its block
 * reports its own address and keeps the earlier one's results. */
static void EvexExceptionInsideBlock(void)
{
    /* inc rax; vaddps xmm0, xmm1, xmm2 */
    static const uint8_t Code[] = {0x48, 0xff, 0xc0, 0x62, 0xf1,
                                   0x74, 0x08, 0x58, 0xc2};
    uc_engine *UC =
        open_with_code(UC_CPU_X86_ICELAKE_SERVER, Code, sizeof(Code));
    uint32_t Mxcsr = 0x1f00;
    uint64_t Rax = INT64_MAX, Rip = 0, Rflags = 0;
    Interrupts Seen = {0};
    uc_hook Hook;

    OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM1, SignalingNaN));
    OK(WRITE_VECTOR(UC, UC_X86_REG_XMM2, Ones));
    OK(uc_reg_write(UC, UC_X86_REG_RAX, &Rax));
    OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, on_interrupt, &Seen, 1, 0));
    OK(uc_emu_start(UC, Insn, Insn + sizeof(Code), 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
    OK(uc_reg_read(UC, UC_X86_REG_RAX, &Rax));
    OK(uc_reg_read(UC, UC_X86_REG_RFLAGS, &Rflags));
    TEST_CHECK(Seen.Count == 1 && Seen.Vector == 19 && Rip == Insn + 3);
    TEST_CHECK(Rax == UINT64_C(0x8000000000000000));
    TEST_CHECK(Rflags & 0x800); /* OF from the increment */
    OK(uc_close(UC));
}

TEST_LIST = {{"RecordedCases", RecordedCases},
             {"InvalidOpcodeWithoutOsxmmexcpt", InvalidOpcodeWithoutOsxmmexcpt},
             {"MasksTakeEffectAtOnce", MasksTakeEffectAtOnce},
             {"EmmsAtPageEnd", EmmsAtPageEnd},
             {"EvexKeepsEarlierFlags", EvexKeepsEarlierFlags},
             {"EvexExceptionInsideBlock", EvexExceptionInsideBlock},
             {NULL, NULL}};
