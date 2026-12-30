/* Original AArch64 FP16 decode regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

/* The FP16 three-same and two-register miscellaneous classes have
 * unallocated encodings. Translating one reached an assertion and aborted
 * the whole process; each now raises an undefined instruction exception,
 * as UDF does. */

static const uint64_t code_start = 0x1000;

static uc_err run_word(uint32_t insn)
{
    uc_engine *uc;
    uint64_t pc = 0;
    uc_err err;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    arm_write_le32(uc, code_start, insn);
    err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);
    if (err != UC_ERR_OK) {
        OK(uc_reg_read(uc, UC_ARM64_REG_PC, &pc));
        TEST_CHECK(pc == code_start);
    }
    OK(uc_close(uc));
    return err;
}

static void test_arm64_fp16_unallocated(void)
{
    static const uint32_t words[] = {0x0ed92cfb, 0x4ec01c00, 0x6ec00c00,
                                     0x0ec02c00};

    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        TEST_CHECK(run_word(words[i]) == UC_ERR_EXCEPTION);
        TEST_MSG("0x%08x", words[i]);
    }
}

/* fadd v0.4h, v1.4h, v2.4h stays allocated. */
static void test_arm64_fp16_fadd(void)
{
    OK(run_word(0x0e421420));
}

/* Two-register miscellaneous FP16: unused opcodes; fabs, fneg and fsqrt
 * in the scalar form, which has none; frecpx in the vector form, which
 * has none. */
static void test_arm64_fp16_two_reg_misc_unallocated(void)
{
    static const uint32_t words[] = {
        0x0e786842, /* fuzzer find: opcode 00110 */
        0x0ef9e81c, /* fuzzer find: opcode 11110 */
        0x5ef8f820, /* fabs h0, h1 */
        0x7ef8f820, /* fneg h0, h1 */
        0x7ef9f820, /* fsqrt h0, h1 */
        0x0ef9f820, /* frecpx v0.4h, v1.4h */
    };

    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        TEST_CHECK(run_word(words[i]) == UC_ERR_EXCEPTION);
        TEST_MSG("0x%08x", words[i]);
    }
}

/* Their allocated forms still run. */
static void test_arm64_fp16_two_reg_misc_allocated(void)
{
    static const uint32_t words[] = {
        0x0ef8f820, /* fabs v0.4h, v1.4h */
        0x2ef8f820, /* fneg v0.4h, v1.4h */
        0x2ef9f820, /* fsqrt v0.4h, v1.4h */
        0x5ef9f820, /* frecpx h0, h1 */
        0x5ef9d820, /* frecpe h0, h1 */
        0x0ef9d820, /* frecpe v0.4h, v1.4h */
    };

    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        TEST_CHECK(run_word(words[i]) == UC_ERR_OK);
        TEST_MSG("0x%08x", words[i]);
    }
}

TEST_LIST = {{"test_arm64_fp16_unallocated", test_arm64_fp16_unallocated},
             {"test_arm64_fp16_fadd", test_arm64_fp16_fadd},
             {"test_arm64_fp16_two_reg_misc_unallocated",
              test_arm64_fp16_two_reg_misc_unallocated},
             {"test_arm64_fp16_two_reg_misc_allocated",
              test_arm64_fp16_two_reg_misc_allocated},
             {NULL, NULL}};
