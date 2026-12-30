/* Original AArch64 common short sequence compression test, NeverD
 * contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

static const uint64_t code_start = 0x10000;
static int undef_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    if (intno == 1) { /* EXCP_UDEF */
        undef_count++;
    }
    OK(uc_emu_stop(uc));
}

/* Runs one instruction with x1 and x2 set; returns x0, or ~0 for an
 * undefined instruction exception. */
static uint64_t run(int model, uint32_t insn, uint64_t x1, uint64_t x2)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t x0 = 0x5555555555555555ULL;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    arm_write_le32(uc, code_start, insn);
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &x0));
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &x1));
    OK(uc_reg_write(uc, UC_ARM64_REG_X2, &x2));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    undef_count = 0;
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, &x0));
    OK(uc_close(uc));
    return undef_count ? ~0ULL : x0;
}

/* CTZ, CNT, ABS and the minimum and maximum instructions: the max model
 * has them; they were all undefined. W forms zero-extend their result, and
 * the immediate forms take a signed immediate for SMAX and SMIN. */
static void test_arm64_cssc_max(void)
{
    static const uint64_t x1 = 0x8000000000000010ULL, x2 = 5;
    static const struct {
        uint32_t insn;
        uint64_t x0;
    } cases[] = {
        {0xdac01820, 4},                     /* ctz x0, x1 */
        {0x5ac01820, 4},                     /* ctz w0, w1 */
        {0xdac01be0, 64},                    /* ctz x0, xzr */
        {0xdac01c20, 2},                     /* cnt x0, x1 */
        {0x5ac01c20, 1},                     /* cnt w0, w1 */
        {0xdac02020, 0x7ffffffffffffff0ULL}, /* abs x0, x1 */
        {0x5ac02020, 0x10},                  /* abs w0, w1 */
        {0x9ac26020, 5},                     /* smax x0, x1, x2 */
        {0x9ac26420, 0x8000000000000010ULL}, /* umax x0, x1, x2 */
        {0x1ac26820, 5},                     /* smin w0, w1, w2 */
        {0x1ac26c20, 5},                     /* umin w0, w1, w2 */
        {0x91c34820, 0xffffffffffffffd2ULL}, /* smax x0, x1, #-46 */
        {0x11c72020, 200},                   /* umax w0, w1, #200 */
        {0x11ca0020, 0xffffff80},            /* smin w0, w1, #-128 */
        {0x91cffc20, 255},                   /* umin x0, x1, #255 */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint64_t x0 = run(UC_CPU_ARM64_MAX, cases[i].insn, x1, x2);

        TEST_CHECK(x0 == cases[i].x0);
        TEST_MSG("%08x: %llx", cases[i].insn, (unsigned long long)x0);
    }
}

/* A processor without the feature, and the encodings around it, stay
 * undefined. */
static void test_arm64_cssc_undefined(void)
{
    static const uint32_t max_undefined[] = {
        0xdac02420, /* data-processing 1 source, opcode 9 */
        0x9ac27020, /* data-processing 2 source, opcode 0x1c */
        0x91d00020, /* min/max immediate, opc 4 */
    };

    TEST_CHECK(run(UC_CPU_ARM64_A72, 0xdac01820, 1, 0) == ~0ULL);
    TEST_CHECK(run(UC_CPU_ARM64_A72, 0x91c34820, 1, 0) == ~0ULL);
    for (size_t i = 0; i < sizeof(max_undefined) / sizeof(max_undefined[0]);
         i++) {
        TEST_CHECK(run(UC_CPU_ARM64_MAX, max_undefined[i], 1, 0) == ~0ULL);
        TEST_MSG("%08x", max_undefined[i]);
    }
}

TEST_LIST = {{"test_arm64_cssc_max", test_arm64_cssc_max},
             {"test_arm64_cssc_undefined", test_arm64_cssc_undefined},
             {NULL, NULL}};
