/* Original AArch64 state write regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A PSTATE write changes the exception level, which translated code takes
 * from cached state. The cache was not rebuilt, so code kept running at
 * the old level until some other write rebuilt it. */

static const uint64_t code_start = 0x10000;

/* mrs x0, CurrentEL */
static const uint32_t mrs_x0_currentel = 0xd5384240u;

#define PSTATE_DAIF 0x3c0u
#define PSTATE_EL0T 0x0u
#define PSTATE_EL1H 0x5u
#define PSTATE_EL2H 0x9u

static uc_engine *open_arm64(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, &mrs_x0_currentel,
                    sizeof(mrs_x0_currentel)));
    return uc;
}

static uc_err read_current_el(uc_engine *uc, uint32_t pstate, uint64_t *x0)
{
    uc_err err;

    *x0 = 0;
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, x0));
    OK(uc_reg_write(uc, UC_ARM64_REG_PSTATE, &pstate));
    err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, x0));
    return err;
}

static void test_arm64_pstate_write_sets_el(void)
{
    uc_engine *uc = open_arm64();
    uint64_t x0;

    OK(read_current_el(uc, PSTATE_DAIF | PSTATE_EL2H, &x0));
    TEST_CHECK(x0 == 2 << 2);
    TEST_MSG("CurrentEL at EL2: 0x%llx", (unsigned long long)x0);
    OK(read_current_el(uc, PSTATE_DAIF | PSTATE_EL1H, &x0));
    TEST_CHECK(x0 == 1 << 2);
    TEST_MSG("CurrentEL at EL1: 0x%llx", (unsigned long long)x0);
    OK(uc_close(uc));
}

/* MRS CurrentEL is undefined at EL0. */
static void test_arm64_pstate_write_to_el0(void)
{
    uc_engine *uc = open_arm64();
    uint64_t x0;

    uc_assert_err(UC_ERR_EXCEPTION,
                  read_current_el(uc, PSTATE_DAIF | PSTATE_EL0T, &x0));
    OK(uc_close(uc));
}

TEST_LIST = {{"test_arm64_pstate_write_sets_el",
              test_arm64_pstate_write_sets_el},
             {"test_arm64_pstate_write_to_el0", test_arm64_pstate_write_to_el0},
             {NULL, NULL}};
