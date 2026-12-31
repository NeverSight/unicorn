/* Modified by NeverD contributors, 2026-12-31:
 * transfer vector lanes in register order. */
/* Original reciprocal estimate regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include <string.h>

#define UC_X86_ESTIMATE_VALUE(Name, Value) static const uint64_t Name = Value;
#include "x86_reciprocal_estimates.def"
#undef UC_X86_ESTIMATE_VALUE

typedef struct {
    uint32_t Input, Reciprocal, RootReciprocal;
} EstimateCase;

static const EstimateCase Cases[] = {
#define UC_X86_ESTIMATE_CASE(Input, Reciprocal, RootReciprocal)                \
    {Input, Reciprocal, RootReciprocal},
#include "x86_reciprocal_estimates.def"
#undef UC_X86_ESTIMATE_CASE
};

#define CASE_COUNT (sizeof(Cases) / sizeof(Cases[0]))

typedef struct {
    const char *Name;
    uint8_t Bytes[8];
    size_t Size;
    int Root, Lanes, Scalar;
} EstimateForm;

static const EstimateForm Forms[] = {
    {"RCPPS", {0x0f, 0x53, 0xc1}, 3, 0, 4, 0},
    {"RSQRTPS", {0x0f, 0x52, 0xc1}, 3, 1, 4, 0},
    {"RCPSS", {0xf3, 0x0f, 0x53, 0xc1}, 4, 0, 4, 1},
    {"RSQRTSS", {0xf3, 0x0f, 0x52, 0xc1}, 4, 1, 4, 1},
    {"VRCPPS256", {0xc5, 0xfc, 0x53, 0xc1}, 4, 0, 8, 0},
    {"VRSQRTPS256", {0xc5, 0xfc, 0x52, 0xc1}, 4, 1, 8, 0},
};

/* RCP and RSQRT give the processor's table estimates, leave MXCSR alone
 * and, in scalar form, keep the destination's upper lanes. */
static void run_forms(uint64_t Limit)
{
    for (size_t F = 0; F < sizeof(Forms) / sizeof(Forms[0]); ++F) {
        const EstimateForm *Form = &Forms[F];
        TEST_CASE(Form->Name);
        for (size_t First = 0; First < CASE_COUNT; First += Form->Lanes) {
            uc_engine *UC = NULL;
            uint32_t Source[8] = {0}, Result[8], Marker[8];
            uint32_t Mxcsr = DefaultMxcsr;
            for (int L = 0; L < 8; ++L) {
                Marker[L] = 0x12345600u + L;
                Source[L] = Cases[(First + L) % CASE_COUNT].Input;
            }
            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
            OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
            OK(uc_mem_write(UC, Code, Form->Bytes, Form->Size));
            OK(WRITE_VECTOR(UC, UC_X86_REG_YMM1, Source));
            OK(WRITE_VECTOR(UC, UC_X86_REG_YMM0, Marker));
            OK(uc_reg_write(UC, UC_X86_REG_MXCSR, &Mxcsr));
            OK(uc_emu_start(UC, Code, Code + Form->Size, Limit, 0));
            OK(READ_VECTOR(UC, UC_X86_REG_YMM0, Result));
            OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
            for (int L = 0; L < Form->Lanes; ++L) {
                const EstimateCase *Case = &Cases[(First + L) % CASE_COUNT];
                uint32_t Expected = Form->Scalar && L ? Marker[L]
                                    : Form->Root      ? Case->RootReciprocal
                                                      : Case->Reciprocal;
                TEST_CHECK(Result[L] == Expected);
                TEST_MSG("input %08x lane %d: %08x, expected %08x", Case->Input,
                         L, Result[L], Expected);
            }
            TEST_CHECK(Mxcsr == DefaultMxcsr);
            TEST_MSG("mxcsr %04x", Mxcsr);
            OK(uc_close(UC));
            if (Form->Scalar) {
                First -= Form->Lanes - 1;
            }
        }
    }
    TEST_CASE(NULL);
}

static void GenericEntry(void)
{
    run_forms(Timeout);
}

static void ResidentEntry(void)
{
    run_forms(0);
}

TEST_LIST = {
#define UC_X86_ESTIMATE_TEST(Name) {#Name, Name},
#include "x86_reciprocal_estimates.def"
#undef UC_X86_ESTIMATE_TEST
    {NULL, NULL}};
