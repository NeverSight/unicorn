/* Modified by NeverD contributors, 2026-12-31:
 * transfer vector lanes in register order. */
/* Original denormal-operand regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

#define UC_X86_DENORMAL_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_denormal_operands.def"
#undef UC_X86_DENORMAL_VALUE

typedef struct {
    const char *Name;
    uint32_t MxcsrIn, In[4], Source[4], MxcsrOut, Out[4];
    uint8_t Bytes[8];
    size_t Size;
} DenormalCase;

static const DenormalCase Cases[] = {
#define UC_X86_DENORMAL_CASE(Name, MxcsrIn, I0, I1, I2, I3, S0, S1, S2, S3,    \
                             MxcsrOut, O0, O1, O2, O3, ...)                    \
    {#Name,                                                                    \
     MxcsrIn,                                                                  \
     {I0, I1, I2, I3},                                                         \
     {S0, S1, S2, S3},                                                         \
     MxcsrOut,                                                                 \
     {O0, O1, O2, O3},                                                         \
     {__VA_ARGS__},                                                            \
     sizeof((const uint8_t[]){__VA_ARGS__})},
#include "x86_denormal_operands.def"
#undef UC_X86_DENORMAL_CASE
};

/* SSE reports a denormal operand only for inputs an operation reads, and a
 * NaN input of the same operation takes priority over it. */
static void run_cases(uint64_t Limit)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const DenormalCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint32_t Value[4], Mxcsr = Case->MxcsrIn;
        TEST_CASE(Case->Name);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
        memcpy(Value, Case->In, sizeof(Value));
        OK(WRITE_VECTOR(UC, UC_X86_REG_XMM0, Value));
        memcpy(Value, Case->Source, sizeof(Value));
        OK(WRITE_VECTOR(UC, UC_X86_REG_XMM1, Value));
        OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
        OK(uc_emu_start(UC, Code, Code + Case->Size, Limit, 0));
        OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
        OK(READ_VECTOR(UC, UC_X86_REG_XMM0, Value));
        TEST_CHECK(Mxcsr == Case->MxcsrOut);
        TEST_MSG("mxcsr %04x", Mxcsr);
        TEST_CHECK(memcmp(Value, Case->Out, sizeof(Value)) == 0);
        TEST_MSG("xmm0 %08x %08x %08x %08x", Value[0], Value[1], Value[2],
                 Value[3]);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

typedef struct {
    const char *Name;
    uint32_t MxcsrIn, Addend, Left, Right, MxcsrOut, Result;
} FusedCase;

static const FusedCase FusedCases[] = {
#define UC_X86_DENORMAL_FUSED(Name, MxcsrIn, Addend, Left, Right, MxcsrOut,    \
                              Result)                                          \
    {#Name, MxcsrIn, Addend, Left, Right, MxcsrOut, Result},
#include "x86_denormal_operands.def"
#undef UC_X86_DENORMAL_FUSED
};

/* A fused operation reports a denormal operand only when no input is a NaN
 * and the operation is not invalid. */
static void FusedPriority(void)
{
    static const uint8_t Bytes[] = {0xc4, 0xe2, 0x71, 0xb9, 0xc2};
    for (size_t I = 0; I < sizeof(FusedCases) / sizeof(FusedCases[0]); ++I) {
        const FusedCase *Case = &FusedCases[I];
        uc_engine *UC = NULL;
        uint32_t Value[4] = {0}, Mxcsr = Case->MxcsrIn;
        TEST_CASE(Case->Name);
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_write(UC, Code, Bytes, sizeof(Bytes)));
        Value[0] = Case->Addend;
        OK(WRITE_VECTOR(UC, UC_X86_REG_XMM0, Value));
        Value[0] = Case->Left;
        OK(WRITE_VECTOR(UC, UC_X86_REG_XMM1, Value));
        Value[0] = Case->Right;
        OK(WRITE_VECTOR(UC, UC_X86_REG_XMM2, Value));
        OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
        OK(uc_emu_start(UC, Code, Code + sizeof(Bytes), 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
        OK(READ_VECTOR(UC, UC_X86_REG_XMM0, Value));
        TEST_CHECK(Mxcsr == Case->MxcsrOut);
        TEST_MSG("mxcsr %04x", Mxcsr);
        TEST_CHECK(Value[0] == Case->Result);
        TEST_MSG("xmm0 %08x", Value[0]);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

static void GenericEntry(void)
{
    run_cases(Timeout);
}
static void ResidentEntry(void)
{
    run_cases(0);
}

TEST_LIST = {
#define UC_X86_DENORMAL_TEST(Name) {#Name, Name},
#include "x86_denormal_operands.def"
#undef UC_X86_DENORMAL_TEST
    {NULL, NULL}};
