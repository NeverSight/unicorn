/* Original m68k CPU model regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Each uc_cpu_m68k value builds the model it names. The 680x0 values
 * were one place off: UC_CPU_M68K_M68000 built a 68020 and
 * UC_CPU_M68K_M68060 a ColdFire 5206. */

static const uint64_t code_start = 0x1000;

static uc_err run_model(int model, const char *code, size_t len)
{
    uc_engine *uc;
    uc_err err;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    err = uc_emu_start(uc, code_start, code_start + len, 0, 0);
    OK(uc_close(uc));
    return err;
}

/* muls.l d1, d0 is a 68020 instruction. */
static void test_m68k_68000_and_68020(void)
{
    static const char muls_l[] = "\x4c\x01\x08\x00";

    uc_assert_err(UC_ERR_EXCEPTION,
                  run_model(UC_CPU_M68K_M68000, muls_l, sizeof(muls_l) - 1));
    OK(run_model(UC_CPU_M68K_M68020, muls_l, sizeof(muls_l) - 1));
}

/* ColdFire has no byte form of ORI; the 68060 has. */
static void test_m68k_68060_and_coldfire(void)
{
    static const char ori_b[] = "\x00\x00\x00\x00";

    OK(run_model(UC_CPU_M68K_M68060, ori_b, sizeof(ori_b) - 1));
    uc_assert_err(UC_ERR_EXCEPTION,
                  run_model(UC_CPU_M68K_M5206, ori_b, sizeof(ori_b) - 1));
}

TEST_LIST = {{"test_m68k_68000_and_68020", test_m68k_68000_and_68020},
             {"test_m68k_68060_and_coldfire", test_m68k_68060_and_coldfire},
             {NULL, NULL}};
