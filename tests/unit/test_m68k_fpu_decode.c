/* Original m68k FPU decode regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-23: invalid operands take the
 * line F exception; FDBcc and FTRAPcc. */
#include "unicorn_test.h"

/* FPU instructions the translator could not express made it read
 * uninitialised state or abort the host process. They now raise an
 * exception: a reserved conditional predicate takes the F-line exception,
 * and an operand too wide for a data register makes the address invalid. */

static const uint64_t code_start = 0x1000;

static void stop_on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    *(uint32_t *)user_data = intno;
    uc_emu_stop(uc);
}

/* Runs one instruction; returns the exception number it raised, or 0. */
static uint32_t run_one(int model, const char *code, size_t len,
                        uint32_t *d0, uint32_t *pc)
{
    uc_engine *uc;
    uc_hook hook;
    uint32_t intno = 0;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    if (model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, model));
    }
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    OK(uc_reg_write(uc, UC_M68K_REG_D0, d0));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_on_interrupt, &intno, 1, 0));
    OK(uc_emu_start(uc, code_start, code_start + 0x100, 0, 1));
    OK(uc_reg_read(uc, UC_M68K_REG_D0, d0));
    OK(uc_reg_read(uc, UC_M68K_REG_PC, pc));
    OK(uc_close(uc));
    return intno;
}

/* Predicates 0x20 to 0x3f are reserved; 0x0f is "true". */
static void test_m68k_fbcc_predicates(void)
{
    static const int models[] = {UC_CPU_M68K_M68040, -1 /* ColdFire */};

    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        uint32_t d0 = 0, pc = 0;

        /* fbt.w .+8 */
        TEST_CHECK(run_one(models[i], "\xf2\x8f\x00\x06", 4, &d0, &pc) == 0);
        TEST_CHECK(pc == code_start + 8);
        TEST_MSG("model %d: pc 0x%x", models[i], pc);
        /* fb<0x20>.w and fb<0x3f>.w */
        TEST_CHECK(run_one(models[i], "\xf2\xa0\x00\x06", 4, &d0, &pc) == 11);
        TEST_CHECK(run_one(models[i], "\xf2\xbf\x00\x06", 4, &d0, &pc) == 11);
    }
}

static void test_m68k_fscc_predicates(void)
{
    uint32_t d0 = 0, pc = 0;

    /* fst d0 */
    TEST_CHECK(run_one(UC_CPU_M68K_M68040, "\xf2\x40\x00\x0f", 4, &d0, &pc) ==
               0);
    TEST_CHECK(d0 == 0xff);
    /* fs<0x20> d0 changes nothing */
    d0 = 0x12345678;
    TEST_CHECK(run_one(UC_CPU_M68K_M68040, "\xf2\x40\x00\x20", 4, &d0, &pc) ==
               11);
    TEST_CHECK(d0 == 0x12345678);
}

/* fmove of a double, extended or packed operand from or to a data
 * register: an operand the instruction does not take, so the line F
 * exception (11). */
static void test_m68k_fmove_wide_data_register(void)
{
    static const char *const wide[] = {
        "\xf2\x00\x54\x00", /* fmove.d d0,fp0 */
        "\xf2\x00\x48\x00", /* fmove.x d0,fp0 */
        "\xf2\x00\x4c\x00", /* fmove.p d0,fp0 */
        "\xf2\x00\x74\x00", /* fmove.d fp0,d0 */
        "\xf2\x00\x68\x00", /* fmove.x fp0,d0 */
        "\xf2\x05\x6d\xfb", /* fmove.p fp0,d5{#123} */
    };
    uint32_t d0 = 0, pc = 0;

    for (size_t i = 0; i < sizeof(wide) / sizeof(wide[0]); i++) {
        TEST_CHECK(run_one(UC_CPU_M68K_M68040, wide[i], 4, &d0, &pc) == 11);
        TEST_MSG("encoding %zu", i);
    }
    /* fmove.l d0,fp0 still works */
    d0 = 7;
    TEST_CHECK(run_one(UC_CPU_M68K_M68040, "\xf2\x00\x40\x00", 4, &d0, &pc) ==
               0);
    TEST_CHECK(pc == code_start + 4);
}

/* Runs ftst.l %d0, then the FPU conditional at code_start + 4, for two
 * instructions; returns the exception number raised, or 0. */
static uint32_t run_after_ftst(const char *code, size_t len, uint32_t d0,
                               uint32_t *d1, uint32_t *pc)
{
    uc_engine *uc;
    uc_hook hook;
    uint32_t intno = 0;

    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68040));
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, "\xf2\x00\x40\x3a", 4)); /* ftst.l %d0 */
    OK(uc_mem_write(uc, code_start + 4, code, len));
    OK(uc_reg_write(uc, UC_M68K_REG_D0, &d0));
    OK(uc_reg_write(uc, UC_M68K_REG_D1, d1));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, stop_on_interrupt, &intno, 1, 0));
    OK(uc_emu_start(uc, code_start, code_start + 0x100, 0, 2));
    OK(uc_reg_read(uc, UC_M68K_REG_D1, d1));
    OK(uc_reg_read(uc, UC_M68K_REG_PC, pc));
    OK(uc_close(uc));
    return intno;
}

/* FDBcc decremented nothing: its opcodes ran as FScc, storing to An. */
static void test_m68k_fdbcc(void)
{
    /* fdbeq %d1, .+0x14 from the displacement word */
    static const char fdbeq[] = "\xf2\x49\x00\x01\x00\x10";
    uint32_t d1, pc;

    /* not equal: decrement and branch */
    d1 = 0xabcd0003;
    TEST_CHECK(run_after_ftst(fdbeq, 6, 5, &d1, &pc) == 0);
    TEST_CHECK(d1 == 0xabcd0002 && pc == code_start + 8 + 0x10);
    TEST_MSG("d1 %x pc %x", d1, pc);
    /* the count runs out at -1: fall through */
    d1 = 0xabcd0000;
    TEST_CHECK(run_after_ftst(fdbeq, 6, 5, &d1, &pc) == 0);
    TEST_CHECK(d1 == 0xabcdffff && pc == code_start + 10);
    /* equal: nothing */
    d1 = 0xabcd0003;
    TEST_CHECK(run_after_ftst(fdbeq, 6, 0, &d1, &pc) == 0);
    TEST_CHECK(d1 == 0xabcd0003 && pc == code_start + 10);
    /* a reserved predicate */
    TEST_CHECK(run_after_ftst("\xf2\x49\x00\x20\x00\x10", 6, 0, &d1, &pc) ==
               11);
}

/* FTRAPcc took the line F exception: its opcodes went to FScc, as a
 * store to a PC-relative or immediate operand. */
static void test_m68k_ftrapcc(void)
{
    uint32_t d1 = 0, pc;

    /* ftrapeq: Z set traps, with the PC after it */
    TEST_CHECK(run_after_ftst("\xf2\x7c\x00\x01", 4, 0, &d1, &pc) == 7);
    TEST_CHECK(pc == code_start + 8);
    TEST_CHECK(run_after_ftst("\xf2\x7c\x00\x01", 4, 5, &d1, &pc) == 0);
    TEST_CHECK(pc == code_start + 8);
    /* ftrapne.w #imm and ftrapt.l #imm */
    TEST_CHECK(run_after_ftst("\xf2\x7a\x00\x0e\x12\x34", 6, 5, &d1, &pc) ==
               7);
    TEST_CHECK(pc == code_start + 10);
    TEST_CHECK(run_after_ftst("\xf2\x7b\x00\x0f\x12\x34\x56\x78", 8, 0,
                              &d1, &pc) == 7);
    TEST_CHECK(pc == code_start + 12);
    /* a reserved predicate */
    TEST_CHECK(run_after_ftst("\xf2\x7c\x00\x20", 4, 0, &d1, &pc) == 11);
}

TEST_LIST = {{"test_m68k_fbcc_predicates", test_m68k_fbcc_predicates},
             {"test_m68k_fdbcc", test_m68k_fdbcc},
             {"test_m68k_ftrapcc", test_m68k_ftrapcc},
             {"test_m68k_fscc_predicates", test_m68k_fscc_predicates},
             {"test_m68k_fmove_wide_data_register",
              test_m68k_fmove_wide_data_register},
             {NULL, NULL}};
