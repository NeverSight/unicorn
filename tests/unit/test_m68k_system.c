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

typedef struct Taken {
    unsigned calls;
    uint32_t number[16], pc[16];
} Taken;

static void on_interrupt(uc_engine *uc, uint32_t number, void *user_data)
{
    Taken *taken = user_data;

    if (taken->calls < COUNT(taken->number)) {
        taken->number[taken->calls] = number;
        taken->pc[taken->calls] = read_reg(uc, UC_M68K_REG_PC);
    }
    taken->calls++;
}

static void stop_at_interrupt(uc_engine *uc, uint32_t number, void *user_data)
{
    on_interrupt(uc, number, user_data);
    OK(uc_emu_stop(uc));
}

/* MOVEC knows the registers of its model. Every other code is an illegal
 * instruction, in both directions. */
static void test_m68k_control_registers_of_models(void)
{
    enum { IllegalInstruction = 4 };
    static const struct {
        int model;
        uint32_t low, high; /* a bit for each of 000-008 and 800-808 */
    } rows[] = {
        /* SFC, DFC, CACR; USP, VBR, CAAR, MSP, ISP */
        {UC_CPU_M68K_M68020, 0x007, 0x01f},
        {UC_CPU_M68K_M68030, 0x007, 0x01f},
        /* and TC, ITT0, ITT1, DTT0, DTT1; no CAAR; MMUSR, URP, SRP */
        {UC_CPU_M68K_M68040, 0x0ff, 0x0fb},
        /* and BUSCR; no MSP, ISP and MMUSR; PCR */
        {UC_CPU_M68K_M68060, 0x1ff, 0x1c3},
    };

    for (size_t i = 0; i < COUNT(rows) * 2 * 2 * 9; i++) {
        const size_t row = i / 36;
        const bool high = i / 18 % 2, to = i / 9 % 2;
        const int reg = i % 9;
        const bool there = (high ? rows[row].high : rows[row].low) >> reg & 1;
        /* movec %d1, reg or reg, %d1 */
        const uint8_t code[] = {0x4e, 0x7a + to, high ? 0x18 : 0x10, reg};
        uc_engine *uc = open_model(rows[row].model, code, sizeof(code));
        Taken taken = {0};
        uc_hook hook;

        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        TEST_CHECK(taken.calls == (there ? 0 : 1) &&
                   (there || (taken.number[0] == IllegalInstruction &&
                              taken.pc[0] == Code)));
        TEST_MSG("model %d, movec %s %x: %u exceptions, the first %u at %x",
                 rows[row].model, to ? "to" : "from", (high ? 0x800 : 0) + reg,
                 taken.calls, taken.number[0], taken.pc[0]);
        OK(uc_close(uc));
    }
}

/* What a control register keeps of a value. The bits of CACR that clear the
 * caches are read as zeros. */
static void test_m68k_control_register_bits(void)
{
    static const struct {
        int model;
        uint16_t reg;
        uint32_t value, kept;
    } rows[] = {
        {UC_CPU_M68K_M68020, 0x002, 0xffffffff, 0x00000003},
        {UC_CPU_M68K_M68030, 0x002, 0xffffffff, 0x00003313},
        {UC_CPU_M68K_M68040, 0x002, 0xffffffff, 0x80008000},
        {UC_CPU_M68K_M68060, 0x002, 0xffffffff, 0xf880e000},
        {UC_CPU_M68K_M68020, 0x802, 0x12345678, 0x12345678},
        {UC_CPU_M68K_M68030, 0x802, 0x12345678, 0x12345678},
        {UC_CPU_M68K_M68060, 0x008, 0xffffffff, 0xf0000000},
        {UC_CPU_M68K_M68060, 0x808, 0x00000000, 0x04300000},
        {UC_CPU_M68K_M68060, 0x808, 0xffffffff, 0x04300083},
    };

    for (size_t i = 0; i < COUNT(rows); i++) {
        /* movec %d1, reg; movec reg, %d2 */
        const uint8_t code[] = {
            0x4e, 0x7b, 0x10 | rows[i].reg >> 8, rows[i].reg & 0xff,
            0x4e, 0x7a, 0x20 | rows[i].reg >> 8, rows[i].reg & 0xff};
        uc_engine *uc = open_model(rows[i].model, code, sizeof(code));
        uint32_t d2;

        write_reg(uc, UC_M68K_REG_D1, rows[i].value);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        d2 = read_reg(uc, UC_M68K_REG_D2);
        TEST_CHECK(d2 == rows[i].kept);
        TEST_MSG("model %d, register %x: %x of %x", rows[i].model, rows[i].reg,
                 d2, rows[i].value);
        if (rows[i].reg == 0x002) {
            write_reg(uc, UC_M68K_REG_CR_CACR, 0);
            write_reg(uc, UC_M68K_REG_CR_CACR, rows[i].value);
            TEST_CHECK(read_reg(uc, UC_M68K_REG_CR_CACR) == rows[i].kept);
        }
        OK(uc_close(uc));
    }
}

/* DFP of the 68060's PCR switches the floating-point unit off: its
 * instructions are line F exceptions. */
static void test_m68k_floating_point_off(void)
{
    enum { LineF = 11 };
    static const struct {
        const char *name;
        uint8_t code[4];
        int length;
    } rows[] = {
        {"fmove.x %fp0, %fp1", {0xf2, 0x00, 0x00, 0x80}, 4},
        {"fnop", {0xf2, 0x80, 0x00, 0x00}, 4},
    };

    for (size_t i = 0; i < 2 * COUNT(rows); i++) {
        const bool off = i % 2;
        const int length = rows[i / 2].length;
        uint8_t code[8] = {0x4e, 0x7b, 0x18, 0x08}; /* movec %d1, %pcr */
        Taken taken = {0};
        uc_engine *uc;
        uc_hook hook;

        memcpy(code + 4, rows[i / 2].code, length);
        uc = open_model(UC_CPU_M68K_M68060, code, sizeof(code));
        write_reg(uc, UC_M68K_REG_A0, Data);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_at_interrupt, &taken, 1,
                       0));
        /* on, and then on or off: the same code is right for both */
        write_reg(uc, UC_M68K_REG_D1, 0);
        OK(uc_emu_start(uc, Code, Code + 4 + length, 0, 0));
        TEST_CHECK(taken.calls == 0);
        write_reg(uc, UC_M68K_REG_D1, off ? 2 : 0);
        OK(uc_emu_start(uc, Code, Code + 4 + length, 0, 0));
        TEST_CHECK(taken.calls == off && (!off || (taken.number[0] == LineF &&
                                                   taken.pc[0] == Code + 4)));
        TEST_MSG("%s, FPU %s: %u exceptions, the first %u at %x",
                 rows[i / 2].name, off ? "off" : "on", taken.calls,
                 taken.number[0], taken.pc[0]);
        OK(uc_close(uc));
    }
}

/* The vector base register has a name in the API, which knew nothing of it. */
static void test_m68k_vector_base(void)
{
    /* movec %vbr, %d2; movec %d1, %vbr */
    static const uint8_t code[] = {0x4e, 0x7a, 0x28, 0x01,
                                   0x4e, 0x7b, 0x18, 0x01};
    uc_engine *uc = open_model(UC_CPU_M68K_M68040, code, sizeof(code));

    write_reg(uc, UC_M68K_REG_CR_VBR, 0x1234);
    write_reg(uc, UC_M68K_REG_D1, 0x5678);
    TEST_CHECK(read_reg(uc, UC_M68K_REG_CR_VBR) == 0x1234);
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(read_reg(uc, UC_M68K_REG_D2) == 0x1234);
    TEST_CHECK(read_reg(uc, UC_M68K_REG_CR_VBR) == 0x5678);
    OK(uc_close(uc));
}

/* The start-up code of a ColdFire says where its memories and peripherals
 * are, with registers that can only be written. */
static void test_m68k_coldfire_base_registers(void)
{
    static const int models[] = {UC_CPU_M68K_M5206, UC_CPU_M68K_M5208,
                                 UC_CPU_M68K_CFV4E, UC_CPU_M68K_ANY};
    static const uint8_t regs[] = {0x00, 0x01, 0x04, 0x05, 0x0d, 0x0e, 0x0f};

    for (size_t i = 0; i < COUNT(models) * COUNT(regs); i++) {
        /* movec %d1, reg; moveq #7, %d0 */
        const uint8_t code[] = {0x4e, 0x7b, 0x1c, regs[i % COUNT(regs)],
                                0x70, 0x07};
        uc_engine *uc = open_model(models[i / COUNT(regs)], code, sizeof(code));
        uc_err err;

        write_reg(uc, UC_M68K_REG_D1, 0x20000001);
        err = uc_emu_start(uc, Code, Code + sizeof(code), 0, 0);
        TEST_CHECK(err == UC_ERR_OK && read_reg(uc, UC_M68K_REG_D0) == 7);
        TEST_MSG("model %d, register c%02x: %s", models[i / COUNT(regs)],
                 code[3], uc_strerror(err));
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_m68k_move_to_sr_changes_stack", test_m68k_move_to_sr_changes_stack},
    {"test_m68k_macsr_to_ccr", test_m68k_macsr_to_ccr},
    {"test_m68k_cas2_one_register", test_m68k_cas2_one_register},
    {"test_m68k_control_registers_of_models", test_m68k_control_registers_of_models},
    {"test_m68k_control_register_bits", test_m68k_control_register_bits},
    {"test_m68k_floating_point_off", test_m68k_floating_point_off},
    {"test_m68k_vector_base", test_m68k_vector_base},
    {"test_m68k_coldfire_base_registers", test_m68k_coldfire_base_registers},
    {NULL, NULL}};
