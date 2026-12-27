/* Original tests of registers an m68k CPU does not have, NeverD contributors,
 * 2026-12-26. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

enum { Code = 0x10000, IllegalInstruction = 4, Supervisor = 0x2700 };

typedef struct Taken {
    unsigned calls;
    uint32_t number;
    uint32_t pc;
} Taken;

static void on_interrupt(uc_engine *uc, uint32_t number, void *user_data)
{
    Taken *taken = user_data;

    taken->calls++;
    taken->number = number;
    OK(uc_reg_read(uc, UC_M68K_REG_PC, &taken->pc));
    OK(uc_emu_stop(uc));
}

/* MOVEC of a control register that is not there is an illegal instruction,
 * and so is WDEBUG without a debug module. */
static void test_m68k_no_control_register(void)
{
    static const struct {
        const char *name;
        int model;
        uint8_t code[4];
        bool illegal;
    } rows[] = {
        /* the 68000 has no MOVEC at all */
        {"68000 movec %vbr, %d1", UC_CPU_M68K_M68000, {0x4e, 0x7a, 0x18, 0x01},
         true},
        {"68020 movec %vbr, %d1", UC_CPU_M68K_M68020, {0x4e, 0x7a, 0x18, 0x01},
         false},
        {"68020 movec 0xfff, %d1", UC_CPU_M68K_M68020, {0x4e, 0x7a, 0x1f, 0xff},
         true},
        {"68020 movec %d1, 0xfff", UC_CPU_M68K_M68020, {0x4e, 0x7b, 0x1f, 0xff},
         true},
        {"68040 movec 0x808, %d1", UC_CPU_M68K_M68040, {0x4e, 0x7a, 0x18, 0x08},
         true},
        {"68040 movec %d1, 0x808", UC_CPU_M68K_M68040, {0x4e, 0x7b, 0x18, 0x08},
         true},
        {"ColdFire movec %d1, %vbr", UC_CPU_M68K_M5206, {0x4e, 0x7b, 0x18, 0x01},
         false},
        {"ColdFire movec %d1, 0xfff", UC_CPU_M68K_M5206, {0x4e, 0x7b, 0x1f, 0xff},
         true},
        {"ColdFire wdebug (%a0)", UC_CPU_M68K_M5206, {0xfb, 0xd0, 0x00, 0x03},
         true},
    };

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        uint32_t d1 = 0x20000, sr = Supervisor;
        Taken taken = {0};
        uc_engine *uc;
        uc_hook hook;
        uc_err err;

        OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, rows[i].model));
        OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, rows[i].code, sizeof(rows[i].code)));
        OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
        OK(uc_reg_write(uc, UC_M68K_REG_D1, &d1));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &taken, 1, 0));
        err = uc_emu_start(uc, Code, Code + sizeof(rows[i].code), 0, 0);
        TEST_CHECK(err == UC_ERR_OK &&
                   taken.calls == (rows[i].illegal ? 1 : 0) &&
                   (!rows[i].illegal || (taken.number == IllegalInstruction &&
                                         taken.pc == Code)));
        TEST_MSG("%s: %s, %u exceptions, the last %u at %x", rows[i].name,
                 uc_strerror(err), taken.calls, taken.number, taken.pc);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_m68k_no_control_register", test_m68k_no_control_register},
    {NULL, NULL}};
