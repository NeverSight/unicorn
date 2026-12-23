/* Original AArch64 FP16 decode regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The FP16 three-same class has unallocated encodings. Translating one
 * reached an assertion and aborted the whole process; each now raises an
 * undefined instruction exception, as UDF does. */

static const uint64_t code_start = 0x1000;

static uc_err run_word(uint32_t insn)
{
    uc_engine *uc;
    uint64_t pc = 0;
    uc_err err;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, &insn, sizeof(insn)));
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

TEST_LIST = {{"test_arm64_fp16_unallocated", test_arm64_fp16_unallocated},
             {"test_arm64_fp16_fadd", test_arm64_fp16_fadd},
             {NULL, NULL}};
