/* Original AArch64 system register hook regression, NeverD contributors,
 * 2026-12-22. Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

/* A UC_HOOK_INSN callback that returns true skips the system register
 * access. For a register the CPU does not define, the skip went nowhere:
 * the block restarted at the instruction and called the hook again,
 * forever. */

static const uint64_t code_start = 0x1000;

static uint32_t skip_access(uc_engine *uc, uc_arm64_reg reg,
                            const uc_arm64_cp_reg *cp_reg, void *user_data)
{
    (*(int *)user_data)++;
    return 1;
}

/* Runs the access, then add x3, x3, #1; returns the hook's call count. */
static int run_skipped(uint32_t insn, int ins, uc_err *err)
{
    uint32_t code[2] = {insn, 0x91000463};
    uc_engine *uc;
    uc_hook hook;
    uint64_t x3 = 0, pc = 0;
    int calls = 0;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    arm_write_words(uc, code_start, code, sizeof(code) / sizeof(*code));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INSN, (void *)skip_access, &calls, 1, 0,
                   ins));
    /* The count only keeps a failure from hanging the test. */
    *err = uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 100);
    OK(uc_reg_read(uc, UC_ARM64_REG_X3, &x3));
    OK(uc_reg_read(uc, UC_ARM64_REG_PC, &pc));
    TEST_CHECK(x3 == 1);
    TEST_CHECK(pc == code_start + sizeof(code));
    OK(uc_close(uc));
    return calls;
}

/* msr s3_1_c15_c2_1, x0 (CPUECTLR_EL1) is not defined on this CPU. */
static void test_arm64_skip_undefined_register(void)
{
    uc_err err;

    TEST_CHECK(run_skipped(0xd519f220, UC_ARM64_INS_MSR, &err) == 1);
    OK(err);
}

/* msr tpidr_el0, x2 and mrs x2, tpidrro_el0 are defined. */
static void test_arm64_skip_defined_register(void)
{
    uc_err err;

    TEST_CHECK(run_skipped(0xd51bd042, UC_ARM64_INS_MSR, &err) == 1);
    OK(err);
    TEST_CHECK(run_skipped(0xd53bd062, UC_ARM64_INS_MRS, &err) == 1);
    OK(err);
}

TEST_LIST = {{"test_arm64_skip_undefined_register",
              test_arm64_skip_undefined_register},
             {"test_arm64_skip_defined_register",
              test_arm64_skip_defined_register},
             {NULL, NULL}};
