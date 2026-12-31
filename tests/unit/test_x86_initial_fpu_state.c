/* Modified by NeverD contributors, 2026-12-31:
 * size the address register and read the integer in guest order. */
/* Original initial floating-point state regression, NeverD contributors,
 * 2026-12-21. Licensed under the same terms as the Unicorn unit tests. */
#include "test_x86_lanes.h"
#include "test_word.h"

#define UC_X86_INITIAL_FPU_VALUE(Name, Value)                                  \
    static const uint64_t Name = Value;
#include "x86_initial_fpu_state.def"
#undef UC_X86_INITIAL_FPU_VALUE

static const uc_mode Modes[] = {UC_MODE_32, UC_MODE_64};

/* A new engine has every x87 exception masked, 64-bit precision, every
 * register empty and MXCSR at its default, in both modes. */
static void RegistersAfterOpen(void)
{
    for (size_t I = 0; I < sizeof(Modes) / sizeof(Modes[0]); ++I) {
        uc_engine *UC = NULL;
        uint16_t FPCW = 0, FPSW = 0xffff, FPTAG = 0;
        uint32_t Mxcsr = 0;
        TEST_CASE(Modes[I] == UC_MODE_32 ? "32" : "64");
        OK(uc_open(UC_ARCH_X86, Modes[I], &UC));
        OK(uc_reg_read(UC, UC_X86_REG_FPCW, &FPCW));
        OK(uc_reg_read(UC, UC_X86_REG_FPSW, &FPSW));
        OK(uc_reg_read(UC, UC_X86_REG_FPTAG, &FPTAG));
        OK(uc_reg_read(UC, UC_X86_REG_MXCSR, &Mxcsr));
        TEST_CHECK(FPCW == Control);
        TEST_MSG("fpcw %04x", FPCW);
        TEST_CHECK(FPSW == Status);
        TEST_MSG("fpsw %04x", FPSW);
        TEST_CHECK(FPTAG == EmptyTags);
        TEST_MSG("fptag %04x", FPTAG);
        TEST_CHECK(Mxcsr == DefaultMxcsr);
        TEST_MSG("mxcsr %04x", Mxcsr);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

/* Code that never runs FNINIT can push, add and pop: the stack starts
 * empty, so nothing overflows, and it is empty again afterwards. */
static void StackUsableWithoutInit(void)
{
    /* fld1; fld1; faddp; fistp dword [ebx] */
    static const uint8_t Bytes[] = {0xd9, 0xe8, 0xd9, 0xe8,
                                    0xde, 0xc1, 0xdb, 0x1b};
    for (size_t I = 0; I < sizeof(Modes) / sizeof(Modes[0]); ++I) {
        uc_engine *UC = NULL;
        uint32_t Value = 0;
        uint16_t FPSW = 0xffff, FPTAG = 0;
        TEST_CASE(Modes[I] == UC_MODE_32 ? "32" : "64");
        OK(uc_open(UC_ARCH_X86, Modes[I], &UC));
        OK(uc_mem_map(UC, Code, PageBytes, UC_PROT_ALL));
        OK(uc_mem_map(UC, Data, PageBytes, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(UC, Code, Bytes, sizeof(Bytes)));
        write_word(UC, Modes[I] == UC_MODE_32 ? UC_X86_REG_EBX : UC_X86_REG_RBX,
                   Data, Modes[I] == UC_MODE_64);
        OK(uc_emu_start(UC, Code, Code + sizeof(Bytes), 0, 0));
        OK(READ_VALUES(UC, Data, &Value, sizeof(Value)));
        OK(uc_reg_read(UC, UC_X86_REG_FPSW, &FPSW));
        OK(uc_reg_read(UC, UC_X86_REG_FPTAG, &FPTAG));
        TEST_CHECK(Value == Sum);
        TEST_MSG("sum %u", Value);
        TEST_CHECK(FPSW == Status);
        TEST_MSG("fpsw %04x", FPSW);
        TEST_CHECK(FPTAG == EmptyTags);
        TEST_MSG("fptag %04x", FPTAG);
        OK(uc_close(UC));
    }
    TEST_CASE(NULL);
}

TEST_LIST = {
#define UC_X86_INITIAL_FPU_TEST(Name) {#Name, Name},
#include "x86_initial_fpu_state.def"
#undef UC_X86_INITIAL_FPU_TEST
    {NULL, NULL}};
