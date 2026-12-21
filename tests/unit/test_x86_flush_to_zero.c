/* Original flush-to-zero regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

#define UC_X86_FTZ_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_flush_to_zero.def"
#undef UC_X86_FTZ_VALUE

typedef struct {
    const char *Name;
    uint32_t MxcsrIn;
    uint64_t Sources[3];
    uint64_t Result;
    uint32_t MxcsrOut;
    uint8_t Bytes[8];
    size_t Size;
} FtzCase;

static const FtzCase Cases[] = {
#define UC_X86_FTZ_CASE(Name, MxcsrIn, X0, X1, X2, Result, MxcsrOut, ...)      \
    {#Name,                                                                    \
     MxcsrIn,                                                                  \
     {X0, X1, X2},                                                             \
     Result,                                                                   \
     MxcsrOut,                                                                 \
     {__VA_ARGS__},                                                            \
     sizeof((uint8_t[]){__VA_ARGS__})},
#include "x86_flush_to_zero.def"
#undef UC_X86_FTZ_CASE
};

/* A product that rounds up to the smallest normal is kept, and a fused
 * result that is tiny at full precision is flushed even when rounding it to
 * a subnormal would reach the smallest normal. */
static void FlushAfterRounding(void)
{
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const FtzCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint32_t Mxcsr = Case->MxcsrIn;
        uint64_t Xmm[2];

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_write(UC, Code, Case->Bytes, Case->Size));
        for (int Reg = 0; Reg < 3; ++Reg) {
            Xmm[0] = Case->Sources[Reg];
            Xmm[1] = 0;
            OK(uc_reg_write(UC, UC_X86_REG_XMM0 + Reg, Xmm));
        }
        OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
        OK(uc_emu_start(UC, Code, Code + Case->Size, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_XMM0, Xmm));
        OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
        TEST_CHECK(Xmm[0] == Case->Result);
        TEST_MSG("%s: result %016llx", Case->Name, (unsigned long long)Xmm[0]);
        TEST_CHECK(Mxcsr == Case->MxcsrOut);
        TEST_MSG("%s: mxcsr %04x", Case->Name, Mxcsr);
        OK(uc_close(UC));
    }
}

TEST_LIST = {
#define UC_X86_FTZ_TEST(Name) {#Name, Name},
#include "x86_flush_to_zero.def"
#undef UC_X86_FTZ_TEST
    {NULL, NULL}};
