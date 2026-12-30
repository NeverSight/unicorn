/* Original ARM M-profile exception return regression, NeverD contributors,
 * 2026-12-22. Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

/* A handler returns by branching to an EXC_RETURN value, which pops the
 * exception frame. That never happened: the run reported the branch as
 * exception 8 and stopped with the magic value in the PC. Unicorn takes
 * exceptions through hooks, so a test enters handler mode by writing
 * xPSR and building the frame itself. */

static const uint64_t handler = 0x1000;
static const uint64_t thread = 0x2000;
static const uint32_t msp = 0x20000f00;
static const uint32_t psp = 0x20000e00;

/* r0, r1, r2, r3, r12, lr, return address, xPSR */
static void write_frame(uc_engine *uc, uint32_t sp, uint32_t xpsr)
{
    uint32_t frame[8] = {1, 2, 3, 4, 12, 0x08000201, (uint32_t)thread, xpsr};

    arm_write_words(uc, sp, frame, sizeof(frame) / sizeof(*frame));
}

static uint32_t reg(uc_engine *uc, int id)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, id, &value));
    return value;
}

/* bx lr in a handler for exception 3, with lr and the frame's xPSR as
 * given; the code it returns to sets r0 to 42. */
static uc_engine *run_return(uint32_t exc_return, uint32_t frame_sp,
                             uint32_t frame_xpsr, uc_err *err)
{
    static const char bx_lr[] = "\x70\x47";
    static const char movs_nop[] = "\x2a\x20\x00\xbf";
    uc_engine *uc;
    uint32_t xpsr = 0x01000003, main_sp = msp, process_sp = psp;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_M3));
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x20000000, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, handler, bx_lr, 2));
    OK(uc_mem_write(uc, thread, movs_nop, 4));
    write_frame(uc, frame_sp, frame_xpsr);
    OK(uc_reg_write(uc, UC_ARM_REG_XPSR, &xpsr));
    OK(uc_reg_write(uc, UC_ARM_REG_MSP, &main_sp));
    OK(uc_reg_write(uc, UC_ARM_REG_PSP, &process_sp));
    OK(uc_reg_write(uc, UC_ARM_REG_LR, &exc_return));
    *err = uc_emu_start(uc, handler | 1, thread + 4, 0, 10);
    return uc;
}

/* To Thread mode on the main stack. */
static void test_arm_m_return_to_thread_msp(void)
{
    uc_err err;
    uc_engine *uc = run_return(0xfffffff9, msp, 0x01000000, &err);

    OK(err);
    TEST_CHECK(reg(uc, UC_ARM_REG_R0) == 42);
    TEST_CHECK(reg(uc, UC_ARM_REG_R1) == 2);
    TEST_CHECK(reg(uc, UC_ARM_REG_R12) == 12);
    TEST_CHECK(reg(uc, UC_ARM_REG_LR) == 0x08000201);
    TEST_CHECK(reg(uc, UC_ARM_REG_PC) == thread + 4);
    TEST_CHECK(reg(uc, UC_ARM_REG_SP) == msp + 0x20);
    TEST_CHECK(reg(uc, UC_ARM_REG_IPSR) == 0);
    OK(uc_close(uc));
}

/* To Thread mode on the process stack, which becomes the current one. */
static void test_arm_m_return_to_thread_psp(void)
{
    uc_err err;
    uc_engine *uc = run_return(0xfffffffd, psp, 0x01000000, &err);

    OK(err);
    TEST_CHECK(reg(uc, UC_ARM_REG_R0) == 42);
    TEST_CHECK(reg(uc, UC_ARM_REG_SP) == psp + 0x20);
    TEST_CHECK(reg(uc, UC_ARM_REG_MSP) == msp);
    TEST_CHECK((reg(uc, UC_ARM_REG_CONTROL) & 2) == 2);
    OK(uc_close(uc));
}

/* To the handler of exception 11 that was running, on the main stack. */
static void test_arm_m_return_to_handler(void)
{
    uc_err err;
    uc_engine *uc = run_return(0xfffffff1, msp, 0x0100000b, &err);

    OK(err);
    TEST_CHECK(reg(uc, UC_ARM_REG_R0) == 42);
    TEST_CHECK(reg(uc, UC_ARM_REG_IPSR) == 11);
    TEST_CHECK(reg(uc, UC_ARM_REG_SP) == msp + 0x20);
    OK(uc_close(uc));
}

/* A frame whose xPSR has SPREALIGN set gives back its padding word. */
static void test_arm_m_return_realigns(void)
{
    uc_err err;
    uc_engine *uc = run_return(0xfffffff9, msp, 0x01000200, &err);

    OK(err);
    TEST_CHECK(reg(uc, UC_ARM_REG_SP) == msp + 0x24);
    OK(uc_close(uc));
}

/* A reserved EXC_RETURN, and a return to Thread mode whose frame names an
 * exception, fail their checks: the run reports them as before. */
static void test_arm_m_return_failures(void)
{
    uc_err err;
    uc_engine *uc;

    uc = run_return(0xfffffff5, msp, 0x01000000, &err);
    uc_assert_err(UC_ERR_EXCEPTION, err);
    TEST_CHECK(reg(uc, UC_ARM_REG_R0) != 42);
    OK(uc_close(uc));

    uc = run_return(0xfffffff9, msp, 0x01000003, &err);
    uc_assert_err(UC_ERR_EXCEPTION, err);
    TEST_CHECK(reg(uc, UC_ARM_REG_R0) != 42);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_arm_m_return_to_thread_msp",
              test_arm_m_return_to_thread_msp},
             {"test_arm_m_return_to_thread_psp",
              test_arm_m_return_to_thread_psp},
             {"test_arm_m_return_to_handler", test_arm_m_return_to_handler},
             {"test_arm_m_return_realigns", test_arm_m_return_realigns},
             {"test_arm_m_return_failures", test_arm_m_return_failures},
             {NULL, NULL}};
