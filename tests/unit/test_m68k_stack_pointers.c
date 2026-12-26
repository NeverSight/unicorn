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

TEST_LIST = {
    {"test_m68k_first_status_write", test_m68k_first_status_write},
    {"test_m68k_stack_pointer_names", test_m68k_stack_pointer_names},
    {"test_m68k_movec_stack_pointers", test_m68k_movec_stack_pointers},
    {NULL, NULL},
};
