/* Original m68k RTE regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* RTE pops its exception frame and returns. It was reported to interrupt
 * hooks as an exception instead, again on every attempt, so the run
 * never got past it. */

static const uint64_t code_start = 0x1000;
static const uint64_t return_pc = 0x1234;
static const uint64_t stack = 0x8000;

static void check_rte(int model, const char *frame, size_t len,
                      uint32_t a7_after, uint32_t sr_after)
{
    static const char rte[] = "\x4e\x73";
    static const char nop[] = "\x4e\x71";
    uc_engine *uc;
    uint32_t sr = 0x2700, a7 = (uint32_t)stack, pc = 0;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    if (model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, model));
    }
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, rte, 2));
    OK(uc_mem_write(uc, return_pc, nop, 2));
    OK(uc_mem_write(uc, stack, frame, len));
    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
    OK(uc_reg_write(uc, UC_M68K_REG_A7, &a7));
    OK(uc_emu_start(uc, code_start, return_pc + 2, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_PC, &pc));
    OK(uc_reg_read(uc, UC_M68K_REG_A7, &a7));
    OK(uc_reg_read(uc, UC_M68K_REG_SR, &sr));
    TEST_CHECK(pc == return_pc + 2);
    TEST_CHECK(a7 == a7_after);
    TEST_CHECK(sr == sr_after);
    TEST_MSG("pc 0x%x a7 0x%x sr 0x%x", pc, a7, sr);
    OK(uc_close(uc));
}

/* The default ColdFire V4e: a format, vector and SR longword, then PC. */
static void test_m68k_rte_coldfire(void)
{
    check_rte(-1, "\x41\x00\x27\x00\x00\x00\x12\x34", 8, 0x8008, 0x2700);
}

/* The 68000: SR, then PC. */
static void test_m68k_rte_68000(void)
{
    check_rte(UC_CPU_M68K_M68000, "\x27\x04\x00\x00\x12\x34", 6, 0x8006,
              0x2704);
}

/* The 68040: SR, PC, then a format 0 word. */
static void test_m68k_rte_68040(void)
{
    check_rte(UC_CPU_M68K_M68040, "\x27\x04\x00\x00\x12\x34\x00\x00", 8,
              0x8008, 0x2704);
}

TEST_LIST = {{"test_m68k_rte_coldfire", test_m68k_rte_coldfire},
             {"test_m68k_rte_68000", test_m68k_rte_68000},
             {"test_m68k_rte_68040", test_m68k_rte_68040},
             {NULL, NULL}};
