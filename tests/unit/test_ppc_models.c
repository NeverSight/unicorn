/* Original PPC CPU model regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Selecting an e200 model registered two of its special registers twice,
 * and QEMU then exited the whole process. Every model can be used now. */

static const uint64_t code_start = 0x10000;

/* mfspr r3, pvr */
static const char mfpvr[] = "\x7c\x7f\x42\xa6";

static uint64_t read_pvr(uc_mode mode, int model)
{
    uc_engine *uc;
    uint64_t r3 = 0;

    OK(uc_open(UC_ARCH_PPC, mode | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    /* Book E cores translate fetches through their TLB. */
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, mfpvr, 4));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    if (mode & UC_MODE_PPC64) {
        OK(uc_reg_read(uc, UC_PPC_REG_3, &r3));
    } else {
        uint32_t r3_32 = 0;
        OK(uc_reg_read(uc, UC_PPC_REG_3, &r3_32));
        r3 = r3_32;
    }
    OK(uc_close(uc));
    return r3;
}

static void test_ppc_e200_models(void)
{
    TEST_CHECK(read_pvr(UC_MODE_PPC32, UC_CPU_PPC32_E200Z5) == 0x81000000);
    TEST_CHECK(read_pvr(UC_MODE_PPC32, UC_CPU_PPC32_E200Z6) == 0x81120000);
}

/* Every model opens, runs its first instruction and closes. */
static void test_ppc_every_model(void)
{
    for (int model = 0; model < UC_CPU_PPC32_ENDING; model++) {
        TEST_CHECK(read_pvr(UC_MODE_PPC32, model) != 0);
        TEST_MSG("ppc32 model %d", model);
    }
    for (int model = 0; model < UC_CPU_PPC64_ENDING; model++) {
        TEST_CHECK(read_pvr(UC_MODE_PPC64, model) != 0);
        TEST_MSG("ppc64 model %d", model);
    }
}

TEST_LIST = {{"test_ppc_e200_models", test_ppc_e200_models},
             {"test_ppc_every_model", test_ppc_every_model},
             {NULL, NULL}};
