/* Original tests of the system state of the m68k models, NeverD contributors,
 * 2026-12-27. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, Data = 0x20000, Stack = 0x30000, Size = 0x1000 };
enum { Supervisor = 0x2700, Master = 0x3700 };

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

static uint32_t read_reg(uc_engine *uc, int reg)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_reg(uc_engine *uc, int reg, uint32_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static uint32_t read_long(uc_engine *uc, uint32_t address)
{
    uint8_t b[4];

    OK(uc_mem_read(uc, address, b, 4));
    return (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
}

static void write_long(uc_engine *uc, uint32_t address, uint32_t value)
{
    const uint8_t b[4] = {value >> 24, value >> 16 & 0xff, value >> 8 & 0xff,
                          value & 0xff};

    OK(uc_mem_write(uc, address, b, 4));
}

/* An engine of the model in supervisor mode with the program in place */
static uc_engine *open_model(int model, const void *code, size_t length)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Stack, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, length));
    write_reg(uc, UC_M68K_REG_SR, Supervisor);
    write_reg(uc, UC_M68K_REG_A7, Stack + 0x100);
    return uc;
}

/* The source of MOVE to SR is read with one stack pointer, and A7 is another
 * one behind it: the step of (A7)+ and -(A7) belongs to the first. */
static void test_m68k_move_to_sr_changes_stack(void)
{
    static const int models[] = {UC_CPU_M68K_M68000, UC_CPU_M68K_M68020,
                                 UC_CPU_M68K_M68030, UC_CPU_M68K_M68040,
                                 UC_CPU_M68K_M68060};
    static const struct {
        const char *name;
        uint8_t code[2];
        int32_t step;
    } rows[] = {
        {"move.w (%a7)+, %sr", {0x46, 0xdf}, 2},
        {"move.w -(%a7), %sr", {0x46, 0xe7}, -2},
        {"move.w (%a7), %sr", {0x46, 0xd7}, 0},
    };

    for (size_t i = 0; i < COUNT(models) * COUNT(rows) * 2; i++) {
        const int model = models[i / 2 % COUNT(models)];
        const size_t row = i / 2 / COUNT(models);
        const bool master = i % 2;
        const uint32_t sr = master ? Master : 0;
        uint32_t a7, old;
        uc_engine *uc;

        if (master && model != UC_CPU_M68K_M68020 &&
            model != UC_CPU_M68K_M68030 && model != UC_CPU_M68K_M68040) {
            continue;
        }
        uc = open_model(model, rows[row].code, 2);
        write_reg(uc, UC_M68K_REG_CR_USP, Stack + 0x200);
        write_reg(uc, UC_M68K_REG_CR_MSP, Stack + 0x300);
        write_long(uc, Stack + 0x100 + (rows[row].step < 0 ? -2 : 0), sr << 16);
        OK(uc_emu_start(uc, Code, Code + 2, 0, 0));
        TEST_CHECK(read_reg(uc, UC_M68K_REG_SR) == sr);
        a7 = read_reg(uc, UC_M68K_REG_A7);
        write_reg(uc, UC_M68K_REG_SR, Supervisor);
        old = read_reg(uc, UC_M68K_REG_A7);
        TEST_CHECK(a7 == Stack + (master ? 0x300 : 0x200) &&
                   old == Stack + 0x100 + rows[row].step);
        TEST_MSG("model %d, %s, SR %x: A7 is %x, and %x is left of the first",
                 model, rows[row].name, sr, a7, old);
        OK(uc_close(uc));
    }
}

/* MOVE MACSR,CCR copies N, Z, V and EV, and clears X. It wrote the whole
 * status register: the program went on in user mode. */
static void test_m68k_macsr_to_ccr(void)
{
    static const int models[] = {UC_CPU_M68K_M5208, UC_CPU_M68K_CFV4E};

    for (int i = 0; i < 32; i++) {
        /* move.l #i, %macsr; move.l %macsr, %ccr */
        const uint8_t code[] = {0xa9, 0x3c, 0, 0, 0, i % 16, 0xa9, 0xc0};
        uc_engine *uc = open_model(models[i / 16], code, sizeof(code));
        uint32_t sr;

        write_reg(uc, UC_M68K_REG_SR, Supervisor | 0x1f);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        sr = read_reg(uc, UC_M68K_REG_SR);
        TEST_CHECK(sr == (Supervisor | i % 16));
        TEST_MSG("MACSR %x: SR is %x", i % 16, sr);
        OK(uc_close(uc));
    }
}

/* CAS2 with one register for both comparisons: when they fail, it gets the
 * first operand. */
static void test_m68k_cas2_one_register(void)
{
    static const int models[] = {UC_CPU_M68K_M68020, UC_CPU_M68K_M68030,
                                 UC_CPU_M68K_M68040};

    for (size_t i = 0; i < 2 * COUNT(models); i++) {
        const bool is_long = i % 2;
        /* cas2.w or .l %d0:%d0, %d1:%d2, (%a0):(%a1) */
        const uint8_t code[] = {
            is_long ? 0x0e : 0x0c, 0xfc, 0x80, 0x40, 0x90, 0x80};
        uc_engine *uc = open_model(models[i / 2], code, sizeof(code));
        uint32_t d0, z;

        write_long(uc, Data, 0x11112222);
        write_long(uc, Data + 0x10, 0x33334444);
        write_reg(uc, UC_M68K_REG_A0, Data);
        write_reg(uc, UC_M68K_REG_A1, Data + 0x10);
        write_reg(uc, UC_M68K_REG_D0, 0x55556666);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        d0 = read_reg(uc, UC_M68K_REG_D0);
        z = read_reg(uc, UC_M68K_REG_SR) & 4;
        TEST_CHECK(d0 == (is_long ? 0x11112222 : 0x55551111) && z == 0);
        TEST_MSG("model %d, %s: D0 is %x", models[i / 2],
                 is_long ? "cas2.l" : "cas2.w", d0);
        TEST_CHECK(read_long(uc, Data) == 0x11112222 &&
                   read_long(uc, Data + 0x10) == 0x33334444);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_m68k_move_to_sr_changes_stack", test_m68k_move_to_sr_changes_stack},
    {"test_m68k_macsr_to_ccr", test_m68k_macsr_to_ccr},
    {"test_m68k_cas2_one_register", test_m68k_cas2_one_register},
    {NULL, NULL}};
