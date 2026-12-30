/* Original ARM NEON alignment regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

/* A NEON element or structure load or store with an alignment qualifier,
 * such as [r1:128], takes an Alignment fault when the address is not
 * aligned to it, whatever SCTLR.A says. Every form completed instead. */

static const uint64_t code_start = 0x1000;
static const uint32_t data_start = 0x10000;

static uc_err run_word(uint32_t insn, uint32_t r1)
{
    uc_engine *uc;
    uint32_t cpacr = 0xf << 20, fpexc = 0x40000000;
    uc_err err;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A15));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x1000, UC_PROT_ALL));
    arm_write_le32(uc, code_start, insn);
    OK(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &cpacr));
    OK(uc_reg_write(uc, UC_ARM_REG_FPEXC, &fpexc));
    OK(uc_reg_write(uc, UC_ARM_REG_R1, &r1));
    err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);
    OK(uc_close(uc));
    return err;
}

static const struct {
    const char *name;
    uint32_t insn;
    uint32_t align;
} ops[] = {
    {"vld1.32 {d0, d1}, [r1:128]", 0xf4210aaf, 16},
    {"vld1.8 {d0-d3}, [r1:256]", 0xf421023f, 32},
    {"vst1.64 {d0}, [r1:64]", 0xf40107df, 8},
    {"vld1.32 {d0[1]}, [r1:32]", 0xf4a108bf, 4},
    {"vld4.32 {d0[]-d3[]}, [r1:128]", 0xf4a10fdf, 16},
    {"vld2.16 {d0[], d1[]}, [r1:32]", 0xf4a10d5f, 4},
    {"vst4.16 {d0[1]-d3[1]}, [r1:64]", 0xf481075f, 8},
    {"vld2.32 {d0[0], d1[0]}, [r1:64]", 0xf4a1091f, 8},
};

static void test_arm_neon_align_qualifier(void)
{
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        uint32_t step = ops[i].align / 2;

        /* aligned to half the request: faults */
        TEST_CHECK(run_word(ops[i].insn, data_start + step) ==
                   UC_ERR_EXCEPTION);
        TEST_MSG("%s at +%u", ops[i].name, step);
        /* aligned: runs */
        TEST_CHECK(run_word(ops[i].insn, data_start + ops[i].align) ==
                   UC_ERR_OK);
        TEST_MSG("%s at +%u", ops[i].name, ops[i].align);
    }
}

/* Without a qualifier, an unaligned address is allowed. */
static void test_arm_neon_align_none(void)
{
    /* vld1.32 {d0}, [r1] */
    OK(run_word(0xf421078f, data_start + 1));
}

TEST_LIST = {{"test_arm_neon_align_qualifier", test_arm_neon_align_qualifier},
             {"test_arm_neon_align_none", test_arm_neon_align_none},
             {NULL, NULL}};
