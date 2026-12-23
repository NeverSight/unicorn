/* Original PPC G4 optional-instruction regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The 7450 family manual lists fsqrt and fsqrts as optional instructions
 * the processor does not implement, so they are illegal there. The models
 * of the 7440, 7445, 7450, 7455 and 7457 families executed them. A 970
 * implements them. */

static const uint64_t code_start = 0x10000;

static int hook_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    OK(uc_emu_stop(uc));
}

static uc_engine *open_model(uc_mode mode, int model, const char *code,
                             uint64_t f2)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t msr = 0;

    OK(uc_open(UC_ARCH_PPC, mode | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, 4));
    OK(uc_reg_read(uc, UC_PPC_REG_MSR, &msr));
    msr |= 1 << 13; /* FP */
    OK(uc_reg_write(uc, UC_PPC_REG_MSR, &msr));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR2, &f2));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    return uc;
}

static void test_ppc_g4_lacks_fsqrt(void)
{
    static const int models[] = {
        UC_CPU_PPC32_7441_V2_1,  UC_CPU_PPC32_7445_V3_2,
        UC_CPU_PPC32_7450_V2_1,  UC_CPU_PPC32_7451_V2_10,
        UC_CPU_PPC32_7455_V3_2,  UC_CPU_PPC32_7457A_V1_2,
    };
    static const char *const codes[] = {
        "\xfc\x20\x10\x2c", /* fsqrt 1, 2 */
        "\xec\x20\x10\x2c", /* fsqrts 1, 2 */
    };

    for (size_t m = 0; m < sizeof(models) / sizeof(models[0]); m++) {
        for (size_t c = 0; c < 2; c++) {
            uc_engine *uc = open_model(UC_MODE_PPC32, models[m], codes[c],
                                       0x4010000000000000ULL);

            OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
            TEST_CHECK(hook_count == 1);
            TEST_MSG("model %d, %s: %d interrupts", models[m],
                     c ? "fsqrts" : "fsqrt", hook_count);
            OK(uc_close(uc));
        }
    }
}

static void test_ppc_970_has_fsqrt(void)
{
    uc_engine *uc = open_model(UC_MODE_PPC64, UC_CPU_PPC64_970_V2_2,
                               "\xfc\x20\x10\x2c", 0x4010000000000000ULL);
    uint64_t f1 = 0;

    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_FPR1, &f1));
    TEST_CHECK(hook_count == 0);
    TEST_CHECK(f1 == 0x4000000000000000ULL);
    TEST_MSG("f1 0x%016" PRIx64, f1);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_ppc_g4_lacks_fsqrt", test_ppc_g4_lacks_fsqrt},
             {"test_ppc_970_has_fsqrt", test_ppc_970_has_fsqrt},
             {NULL, NULL}};
