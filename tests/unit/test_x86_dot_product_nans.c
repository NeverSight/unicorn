/* Modified by NeverD contributors, 2026-12-31:
 * transfer vector lanes in register order. */
/* Original dot-product NaN regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

#define UC_X86_DOT_NAN_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_dot_product_nans.def"
#undef UC_X86_DOT_NAN_VALUE

typedef struct {
    const char *Name;
    bool Double;
    uint8_t Immediate;
    uint32_t Result[4];
} DotCase;

static const DotCase Cases[] = {
#define UC_X86_DOT_NAN_CASE(Name, Double, Immediate, R0, R1, R2, R3)           \
    {#Name, Double, Immediate, {R0, R1, R2, R3}},
#include "x86_dot_product_nans.def"
#undef UC_X86_DOT_NAN_CASE
};

/* With several NaN products, each element of DPPS and DPPD keeps the NaN
 * that its own order of additions meets first. */
static void run_cases(uint64_t Limit)
{
    static const uint32_t Singles[4] = {0x7fc00001, 0x7fc00002, 0x7fc00003,
                                        0x7fc00004};
    static const uint32_t Doubles[4] = {0x00000001, 0x7ff80000, 0x00000002,
                                        0x7ff80000};
    static const uint32_t SingleOnes[4] = {0x3f800000, 0x3f800000, 0x3f800000,
                                           0x3f800000};
    static const uint32_t DoubleOnes[4] = {0, 0x3ff00000, 0, 0x3ff00000};
    for (size_t I = 0; I < sizeof(Cases) / sizeof(Cases[0]); ++I) {
        const DotCase *Case = &Cases[I];
        uc_engine *UC = NULL;
        uint8_t Bytes[] = {0x66, 0x0f, 0x3a, 0x40, 0xc1, Case->Immediate};
        uint32_t Result[4];
        TEST_CASE(Case->Name);
        Bytes[3] = Case->Double ? 0x41 : 0x40;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_write(UC, Code, Bytes, sizeof(Bytes)));
        OK(WRITE_VECTOR(UC, UC_X86_REG_XMM0, Case->Double ? Doubles : Singles));
        OK(WRITE_VECTOR(UC, UC_X86_REG_XMM1,
                        Case->Double ? DoubleOnes : SingleOnes));
        OK(uc_emu_start(UC, Code, Code + sizeof(Bytes), Limit, 0));
        OK(READ_VECTOR(UC, UC_X86_REG_XMM0, Result));
        TEST_CHECK(memcmp(Result, Case->Result, sizeof(Result)) == 0);
        TEST_MSG("xmm0 %08x %08x %08x %08x", Result[0], Result[1], Result[2],
                 Result[3]);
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
#define UC_X86_DOT_NAN_TEST(Name) {#Name, Name},
#include "x86_dot_product_nans.def"
#undef UC_X86_DOT_NAN_TEST
    {NULL, NULL}};
