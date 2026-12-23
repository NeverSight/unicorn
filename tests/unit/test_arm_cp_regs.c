/* Original ARM coprocessor register regression, NeverD contributors,
 * 2026-12-22. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A coprocessor register with no storage, such as a cache maintenance
 * operation, was read and written at offset 0 of the CPU state, which
 * holds R0: writing ICIALLU through the register API overwrote R0. Such
 * accesses are refused now, as is a new value for a constant. A refused
 * access only warns unless UC_IGNORE_REG_BREAK is set. */

static void strict_register_errors(void)
{
#ifdef _WIN32
    _putenv_s("UC_IGNORE_REG_BREAK", "1");
#else
    setenv("UC_IGNORE_REG_BREAK", "1", 1);
#endif
}

static void test_arm_cp_reg_operation_refused(void)
{
    uc_engine *uc;
    /* MCR p15, 0, Rt, c7, c5, 0 */
    uc_arm_cp_reg iciallu = {.cp = 15, .crn = 7, .crm = 5, .opc1 = 0,
                             .opc2 = 0, .val = 0xdeadbeef};
    uint32_t r0 = 0x11111111;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_reg_write(uc, UC_ARM_REG_R0, &r0));
    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &iciallu));
    strict_register_errors();
    uc_assert_err(UC_ERR_ARG, uc_reg_write(uc, UC_ARM_REG_CP_REG, &iciallu));
    uc_assert_err(UC_ERR_ARG, uc_reg_read(uc, UC_ARM_REG_CP_REG, &iciallu));
    OK(uc_reg_read(uc, UC_ARM_REG_R0, &r0));
    TEST_CHECK(r0 == 0x11111111);
    TEST_MSG("r0 = 0x%08x", r0);
    OK(uc_close(uc));
}

static void test_arm_cp_reg_constant_and_field(void)
{
    uc_engine *uc;
    /* ID_PFR0 is a constant; TPIDRURW has a field. */
    uc_arm_cp_reg id_pfr0 = {.cp = 15, .crn = 0, .crm = 1, .opc1 = 0,
                             .opc2 = 0};
    uc_arm_cp_reg tpidrurw = {.cp = 15, .crn = 13, .crm = 0, .opc1 = 0,
                              .opc2 = 2, .val = 0x1234};
    uint64_t constant;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    strict_register_errors();
    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &id_pfr0));
    constant = id_pfr0.val;
    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &id_pfr0));
    id_pfr0.val = constant ^ 1;
    uc_assert_err(UC_ERR_ARG, uc_reg_write(uc, UC_ARM_REG_CP_REG, &id_pfr0));
    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &id_pfr0));
    TEST_CHECK(id_pfr0.val == constant);

    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &tpidrurw));
    tpidrurw.val = 0;
    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &tpidrurw));
    TEST_CHECK(tpidrurw.val == 0x1234);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_arm_cp_reg_operation_refused",
              test_arm_cp_reg_operation_refused},
             {"test_arm_cp_reg_constant_and_field",
              test_arm_cp_reg_constant_and_field},
             {NULL, NULL}};
