/* Original m68k stack pointer tests, NeverD contributors, 2026-12-25.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A7 is one of the three stack pointers, the one that S and M of SR select.
 * The others are out of sight, and MOVEC reaches all of them. */
enum { Code = 0x1000 };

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

static uc_engine *open_model(int model)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    return uc;
}

/* A new engine is in user mode. Its A7 was the master stack pointer all the
 * same: the first write of SR, also of the value it had, changed A7. */
static void test_m68k_first_status_write(void)
{
    static const int models[] = {
        UC_CPU_M68K_M5206,  UC_CPU_M68K_M68000, UC_CPU_M68K_M68020,
        UC_CPU_M68K_M68030, UC_CPU_M68K_M68040, UC_CPU_M68K_M68060,
        UC_CPU_M68K_M5208,  UC_CPU_M68K_CFV4E,  UC_CPU_M68K_ANY,
    };

    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        uc_engine *uc = open_model(models[i]);
        uint32_t a7;

        write_reg(uc, UC_M68K_REG_A7, 0x1234);
        write_reg(uc, UC_M68K_REG_SR, read_reg(uc, UC_M68K_REG_SR));
        a7 = read_reg(uc, UC_M68K_REG_A7);
        TEST_CHECK(a7 == 0x1234);
        TEST_MSG("model %d: A7 is %x", models[i], a7);
        OK(uc_close(uc));
    }
}

/* USP, MSP and ISP are the names of A7 too while it is that one. */
static void test_m68k_stack_pointer_names(void)
{
    static const int models[] = {UC_CPU_M68K_M68020, UC_CPU_M68K_M68030,
                                 UC_CPU_M68K_M68040};
    static const struct {
        uint32_t sr;
        int reg;
    } used[] = {
        {0, UC_M68K_REG_CR_USP},
        {0x2000, UC_M68K_REG_CR_ISP},
        {0x3000, UC_M68K_REG_CR_MSP},
    };

    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        for (int j = 0; j < 3; j++) {
            uc_engine *uc = open_model(models[i]);

            for (int k = 0; k < 3; k++) {
                write_reg(uc, used[k].reg, 0x1111 * (k + 1));
            }
            TEST_CHECK(read_reg(uc, UC_M68K_REG_A7) == 0x1111);
            write_reg(uc, UC_M68K_REG_SR, used[j].sr);
            TEST_CHECK(read_reg(uc, UC_M68K_REG_A7) == 0x1111u * (j + 1));
            write_reg(uc, UC_M68K_REG_A7, 0x5555);
            for (int k = 0; k < 3; k++) {
                TEST_CHECK(read_reg(uc, used[k].reg) ==
                           (k == j ? 0x5555u : 0x1111u * (k + 1)));
            }
            write_reg(uc, used[j].reg, 0x6666);
            TEST_CHECK(read_reg(uc, UC_M68K_REG_A7) == 0x6666);
            /* The other modes find theirs as they were. */
            for (int k = 0; k < 3; k++) {
                write_reg(uc, UC_M68K_REG_SR, used[k].sr);
                TEST_CHECK(read_reg(uc, UC_M68K_REG_A7) ==
                           (k == j ? 0x6666u : 0x1111u * (k + 1)));
            }
            OK(uc_close(uc));
        }
    }
}

static void test_m68k_movec_stack_pointers(void)
{
    /* movec %msp, %d0; movec %isp, %d1; movec %usp, %d2 */
    static const uint8_t read_all[] = {0x4e, 0x7a, 0x08, 0x03, 0x4e, 0x7a,
                                       0x18, 0x04, 0x4e, 0x7a, 0x28, 0x00};
    /* movec %d3, %isp or %msp; move.l %a7, %d4 */
    uint8_t write_one[] = {0x4e, 0x7b, 0x38, 0x04, 0x28, 0x0f};

    for (int master = 0; master < 2; master++) {
        uc_engine *uc = open_model(UC_CPU_M68K_M68040);
        const uint32_t end = Code + sizeof(read_all) + sizeof(write_one);
        uint32_t msp, isp, usp, a7;

        write_one[3] = master ? 0x03 : 0x04;
        OK(uc_mem_write(uc, Code, read_all, sizeof(read_all)));
        OK(uc_mem_write(uc, Code + sizeof(read_all), write_one,
                        sizeof(write_one)));
        write_reg(uc, UC_M68K_REG_CR_USP, 0x1111);
        write_reg(uc, UC_M68K_REG_CR_ISP, 0x2222);
        write_reg(uc, UC_M68K_REG_CR_MSP, 0x3333);
        write_reg(uc, UC_M68K_REG_SR, master ? 0x3000 : 0x2000);
        write_reg(uc, UC_M68K_REG_A7, 0x5555);
        write_reg(uc, UC_M68K_REG_D3, 0x7777);
        OK(uc_emu_start(uc, Code, end, 0, 0));
        msp = read_reg(uc, UC_M68K_REG_D0);
        isp = read_reg(uc, UC_M68K_REG_D1);
        usp = read_reg(uc, UC_M68K_REG_D2);
        a7 = read_reg(uc, UC_M68K_REG_D4);
        TEST_CHECK(msp == (master ? 0x5555 : 0x3333) &&
                   isp == (master ? 0x2222 : 0x5555) && usp == 0x1111 &&
                   a7 == 0x7777);
        TEST_MSG("M %d: msp %x, isp %x, usp %x, A7 behind a write %x", master,
                 msp, isp, usp, a7);
        OK(uc_close(uc));
    }
}

static void write_long(uc_engine *uc, uint32_t address, uint32_t value)
{
    uint8_t bytes[4] = {value >> 24, value >> 16 & 0xff, value >> 8 & 0xff,
                        value & 0xff};

    OK(uc_mem_write(uc, address, bytes, 4));
}

static uint32_t read_long(uc_engine *uc, uint32_t address)
{
    uint8_t bytes[4];

    OK(uc_mem_read(uc, address, bytes, 4));
    return (uint32_t)bytes[0] << 24 | bytes[1] << 16 | bytes[2] << 8 | bytes[3];
}

/* Instructions that change the stack pointer and name A7 as well */
static void test_m68k_stack_pointer_as_operand(void)
{
    enum {
        Stack = Code + 0x800,
        Any = (1 << UC_CPU_M68K_ENDING) - 1,
        M68040 = 1 << UC_CPU_M68K_M68040,
        From68020 = (1 << UC_CPU_M68K_M68020) | (1 << UC_CPU_M68K_M68030) |
                    (1 << UC_CPU_M68K_M68040),
    };
    static const struct {
        const char *name;
        uint8_t code[6];
        int length;
        int models;
        uint32_t pc, a7;
        uint32_t at, value; /* what is in memory behind it */
    } cases[] = {
        /* the target is A7 in front of the push */
        {"jsr (a7)", {0x4e, 0x97}, 2, Any, Stack, Stack - 4, Stack - 4,
         Code + 2},
        /* A7 as it was is stored, but on the 68040 as it is then */
        {"link a7,#-8", {0x4e, 0x57, 0xff, 0xf8}, 4, Any & ~M68040, Code + 4,
         Stack - 12, Stack - 4, Stack},
        {"link a7,#-8", {0x4e, 0x57, 0xff, 0xf8}, 4, M68040, Code + 4,
         Stack - 12, Stack - 4, Stack - 4},
        /* A7 is the long word that it points to */
        {"unlk a7", {0x4e, 0x5f}, 2, Any, Code + 2, 0x11223344, Stack,
         0x11223344},
        /* a byte steps it by a word, and the digits of PACK are one */
        {"cas.b d0,d1,(a7)+", {0x0a, 0xdf, 0x00, 0x40}, 4, From68020, Code + 4,
         Stack + 2, Stack, 0x11223344},
        {"cas.b d0,d1,-(a7)", {0x0a, 0xe7, 0x00, 0x40}, 4, From68020, Code + 4,
         Stack - 2, Stack, 0x11223344},
        {"pack -(a7),-(a0),#0", {0x81, 0x4f, 0x00, 0x00}, 4, From68020,
         Code + 4, Stack - 2, Stack, 0x11223344},
        {"unpk -(a0),-(a7),#0", {0x8f, 0x88, 0x00, 0x00}, 4, From68020,
         Code + 4, Stack - 2, Stack - 4, 0x0000060a},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int model = 0; model < UC_CPU_M68K_ENDING; model++) {
            uint32_t pc, a7, value;
            uc_engine *uc;

            if (!(cases[i].models & (1 << model))) {
                continue;
            }
            uc = open_model(model);
            OK(uc_mem_write(uc, Code, cases[i].code, cases[i].length));
            write_reg(uc, UC_M68K_REG_SR, 0x2700);
            write_reg(uc, UC_M68K_REG_A7, Stack);
            write_reg(uc, UC_M68K_REG_A0, Code + 0x900);
            write_long(uc, Stack, 0x11223344);
            write_long(uc, Code + 0x8fc, 0x0000006a);
            OK(uc_emu_start(uc, Code, 0, 0, 1));
            pc = read_reg(uc, UC_M68K_REG_PC);
            a7 = read_reg(uc, UC_M68K_REG_A7);
            value = read_long(uc, cases[i].at);
            TEST_CHECK(pc == cases[i].pc && a7 == cases[i].a7 &&
                       value == cases[i].value);
            TEST_MSG("%s, model %d: PC %x, A7 %x, %x at %x", cases[i].name,
                     model, pc, a7, value, cases[i].at);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {
    {"test_m68k_first_status_write", test_m68k_first_status_write},
    {"test_m68k_stack_pointer_names", test_m68k_stack_pointer_names},
    {"test_m68k_movec_stack_pointers", test_m68k_movec_stack_pointers},
    {"test_m68k_stack_pointer_as_operand", test_m68k_stack_pointer_as_operand},
    {NULL, NULL},
};
