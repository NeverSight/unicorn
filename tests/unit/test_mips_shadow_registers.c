/* Original tests of RDPGPR and WRPGPR, NeverD contributors, 2026-12-26.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000 };

static void write_code(uc_engine *uc, uint32_t at, const uint32_t *code,
                       size_t count)
{
    for (size_t i = 0; i < count; i++) {
        const uint8_t bytes[] = {code[i] >> 24, code[i] >> 16, code[i] >> 8,
                                 code[i]};

        OK(uc_mem_write(uc, at + 4 * i, bytes, sizeof(bytes)));
    }
}

/* The previous shadow set of a CPU without shadow sets is the one in use:
 * both instructions see what the instructions before them wrote, and are
 * seen by those behind them. */
static void test_mips_previous_set_in_use(void)
{
    static const uint32_t code[] = {
        0x24840001, /* addiu $a0, $a0, 1 */
        0x41442800, /* rdpgpr $a1, $a0 */
        0x24840001, /* addiu $a0, $a0, 1 */
        0x41c43000, /* wrpgpr $a2, $a0 */
        0x24c70001, /* addiu $a3, $a2, 1 */
    };
    static const int models[] = {UC_CPU_MIPS32_24KF, UC_CPU_MIPS32_74KF,
                                 UC_CPU_MIPS32_MIPS32R6_GENERIC};

    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        uint32_t a0 = 5, a1 = 0, a2 = 0, a3 = 0;
        uc_engine *uc;
        uc_err err;

        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, models[i]));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        write_code(uc, Code, code, sizeof(code) / sizeof(code[0]));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &a0));
        err = uc_emu_start(uc, Code, Code + sizeof(code), 0, 0);
        OK(uc_reg_read(uc, UC_MIPS_REG_A0, &a0));
        OK(uc_reg_read(uc, UC_MIPS_REG_A1, &a1));
        OK(uc_reg_read(uc, UC_MIPS_REG_A2, &a2));
        OK(uc_reg_read(uc, UC_MIPS_REG_A3, &a3));
        TEST_CHECK(err == UC_ERR_OK && a0 == 7 && a1 == 6 && a2 == 7 &&
                   a3 == 8);
        TEST_MSG("model %d: %s, %u %u %u %u, not 7 6 7 8", models[i],
                 uc_strerror(err), a0, a1, a2, a3);
        OK(uc_close(uc));
    }
}

/* Every other set keeps its own registers, and nothing else is there. */
static void test_mips_previous_sets(void)
{
    enum { Sets = 15, Write = Code, Read = Code + 0x100, Size = 12 };
    /* mtc0 $t0, SRSCtl, whose bits 9 to 6 name the previous set; ehb;
     * wrpgpr $at, $a0 or rdpgpr $a1, $at */
    static const uint32_t write[] = {0x40886002, 0x000000c0, 0x41c40800};
    static const uint32_t read[] = {0x40886002, 0x000000c0, 0x41412800};
    uint32_t hi = 0x1111, lo = 0x2222, at = 0x3333;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_34KF));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    write_code(uc, Write, write, 3);
    write_code(uc, Read, read, 3);
    OK(uc_reg_write(uc, UC_MIPS_REG_HI, &hi));
    OK(uc_reg_write(uc, UC_MIPS_REG_LO, &lo));
    OK(uc_reg_write(uc, UC_MIPS_REG_AT, &at));
    for (uint32_t i = 0; i < 2 * Sets; i++) {
        const uint32_t set = i % Sets + 1, code = i < Sets ? Write : Read;
        uint32_t t0 = set << 6, a0 = 0x10 * set, a1 = 0;

        OK(uc_reg_write(uc, UC_MIPS_REG_T0, &t0));
        OK(uc_reg_write(uc, UC_MIPS_REG_A0, &a0));
        OK(uc_emu_start(uc, code, code + Size, 0, 0));
        OK(uc_reg_read(uc, UC_MIPS_REG_A1, &a1));
        TEST_CHECK(i < Sets || a1 == a0);
        TEST_MSG("$at of set %u is %x, not %x", set, a1, a0);
    }
    OK(uc_reg_read(uc, UC_MIPS_REG_HI, &hi));
    OK(uc_reg_read(uc, UC_MIPS_REG_LO, &lo));
    OK(uc_reg_read(uc, UC_MIPS_REG_AT, &at));
    TEST_CHECK(hi == 0x1111 && lo == 0x2222 && at == 0x3333);
    TEST_MSG("HI %x, LO %x, $at %x, not 1111, 2222 and 3333", hi, lo, at);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_mips_previous_set_in_use", test_mips_previous_set_in_use},
             {"test_mips_previous_sets", test_mips_previous_sets},
             {NULL, NULL}};
