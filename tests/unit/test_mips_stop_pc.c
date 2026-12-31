/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original MIPS stop PC regression, NeverD contributors, 2026-12-22, and of
 * the mode at a stop, 2026-12-27.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

/* A run that reaches its until address leaves the PC there: at the first
 * instruction that did not run. In a delay slot, which runs together with
 * its branch, the PC is the branch's, and the run resumes from it. */
#define CODE 0x10000

static uc_engine *open_code(const uint32_t *code, size_t size)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
    guest_write_le_words(uc, CODE, code, size / sizeof(*code));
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

static size_t query_mode(uc_engine *uc)
{
    size_t mode = 0;

    OK(uc_query(uc, UC_QUERY_MODE, &mode));
    return mode;
}

/* A run goes on where it was stopped if it is given the instruction set that
 * it was in, which the query of the mode tells. */
static void test_mode_of_a_stopped_run(void)
{
    enum { Mode = UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, Target = CODE + 0x100 };
    /* jr t9; nop */
    static const char jump[] = "\x03\x20\x00\x08\x00\x00\x00\x00";
    static const struct {
        const char *name;
        int cpu;
        const char *code; /* adds 1 to v0, three times */
    } rows[] = {
        {"microMIPS", UC_CPU_MIPS32_M14K, "\x4c\x42\x4c\x42\x4c\x42"},
        {"MIPS16", UC_CPU_MIPS32_74KF, "\x4a\x01\x4a\x01\x4a\x01"},
    };

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const uint32_t target = Target | 1;
        size_t before, stopped;
        uint32_t pc = 0;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_MIPS, Mode, &uc));
        OK(uc_ctl_set_cpu_model(uc, rows[i].cpu));
        OK(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, CODE, jump, sizeof(jump) - 1));
        OK(uc_mem_write(uc, Target, rows[i].code, 6));
        OK(uc_reg_write(uc, UC_MIPS_REG_T9, &target));
        before = query_mode(uc);
        OK(uc_emu_start(uc, CODE, Target + 6, 0, 3));
        stopped = query_mode(uc);
        TEST_CHECK(before == Mode && stopped == (Mode | UC_MODE_MICRO));
        TEST_MSG("%s: the mode is %zx, and %zx behind the jump", rows[i].name,
                 before, stopped);
        check_reg(uc, UC_MIPS_REG_PC, Target + 2, rows[i].name);
        check_reg(uc, UC_MIPS_REG_V0, 1, rows[i].name);

        OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
        OK(uc_emu_start(uc, pc | (stopped & UC_MODE_MICRO ? 1 : 0), Target + 6,
                        0, 0));
        check_reg(uc, UC_MIPS_REG_PC, Target + 6, rows[i].name);
        check_reg(uc, UC_MIPS_REG_V0, 3, rows[i].name);
        OK(uc_close(uc));
    }
}

/* nanoMIPS is the only instruction set of its cores. */
static void test_mode_of_nanomips(void)
{
    /* addiu a0, a0, 1 */
    static const char code[] = "\x89\x90";
    uc_engine *uc;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_I7200));
    OK(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, CODE, code, sizeof(code) - 1));
    TEST_CHECK(query_mode(uc) == UC_MODE_MIPS32);
    OK(uc_emu_start(uc, CODE, CODE + 2, 0, 0));
    TEST_CHECK(query_mode(uc) == UC_MODE_MIPS32);
    check_reg(uc, UC_MIPS_REG_A0, 1, "a0");
    OK(uc_close(uc));
}

TEST_LIST = {{"test_stop_pc_straight", test_stop_pc_straight},
             {"test_stop_pc_after_branch", test_stop_pc_after_branch},
             {"test_mode_of_a_stopped_run", test_mode_of_a_stopped_run},
             {"test_mode_of_nanomips", test_mode_of_nanomips},
             {"test_stop_pc_in_delay_slot", test_stop_pc_in_delay_slot},
             {NULL, NULL}};
