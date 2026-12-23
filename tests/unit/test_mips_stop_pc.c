/* Original MIPS stop PC regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A run that reaches its until address leaves the PC there: at the first
 * instruction that did not run. In a delay slot, which runs together with
 * its branch, the PC is the branch's, and the run resumes from it. */
#define CODE 0x10000

static uc_engine *open_code(const uint32_t *code, size_t size)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, CODE, code, size));
    return uc;
}

static void check_reg(uc_engine *uc, int reg, uint32_t expected,
                      const char *name)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    TEST_CHECK(value == expected);
    TEST_MSG("%s %#x, expected %#x", name, value, expected);
}

static void test_stop_pc_straight(void)
{
    /* addiu v0, zero, 0x42; addiu v1, zero, 1 */
    static const uint32_t code[] = {0x24020042, 0x24030001, 0};
    uc_engine *uc = open_code(code, sizeof(code));

    OK(uc_emu_start(uc, CODE, CODE + 8, 0, 0));
    check_reg(uc, UC_MIPS_REG_PC, CODE + 8, "pc");
    check_reg(uc, UC_MIPS_REG_V0, 0x42, "v0");
    check_reg(uc, UC_MIPS_REG_V1, 1, "v1");
    OK(uc_close(uc));
}

static void test_stop_pc_after_branch(void)
{
    /* b CODE + 0x10; nop; ...; CODE + 0x10: addiu v0, zero, 0x42 */
    static const uint32_t code[] = {0x10000003, 0, 0, 0, 0x24020042, 0};
    uc_engine *uc = open_code(code, sizeof(code));

    OK(uc_emu_start(uc, CODE, CODE + 0x14, 0, 0));
    check_reg(uc, UC_MIPS_REG_PC, CODE + 0x14, "pc");
    check_reg(uc, UC_MIPS_REG_V0, 0x42, "v0");
    OK(uc_close(uc));
}

/* The run stops at a delay slot that is not at the start of its block. */
static void test_stop_pc_in_delay_slot(void)
{
    /* addiu v0, zero, 1; b CODE + 0x14; addiu v1, zero, 1 (delay slot);
     * ...; CODE + 0x14: addiu a0, zero, 2 */
    static const uint32_t code[] = {0x24020001, 0x10000003, 0x24030001,
                                    0,          0,          0x24040002,
                                    0};
    uc_engine *uc = open_code(code, sizeof(code));
    uint32_t pc = 0;

    OK(uc_emu_start(uc, CODE, CODE + 8, 0, 0));
    check_reg(uc, UC_MIPS_REG_PC, CODE + 4, "pc");
    check_reg(uc, UC_MIPS_REG_V0, 1, "v0");
    check_reg(uc, UC_MIPS_REG_V1, 0, "v1");

    OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
    OK(uc_emu_start(uc, pc, CODE + 0x18, 0, 0));
    check_reg(uc, UC_MIPS_REG_PC, CODE + 0x18, "pc after resuming");
    check_reg(uc, UC_MIPS_REG_V1, 1, "v1 after resuming");
    check_reg(uc, UC_MIPS_REG_A0, 2, "a0 after resuming");
    OK(uc_close(uc));
}

TEST_LIST = {{"test_stop_pc_straight", test_stop_pc_straight},
             {"test_stop_pc_after_branch", test_stop_pc_after_branch},
             {"test_stop_pc_in_delay_slot", test_stop_pc_in_delay_slot},
             {NULL, NULL}};
