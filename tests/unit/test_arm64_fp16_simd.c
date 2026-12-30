/* Original AArch64 half-precision SIMD decoding regression, NeverD
 * contributors, 2026-12-23. Licensed under the same terms as the Unicorn
 * unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

static const uint64_t code_start = 0x1000;

/* An undefined instruction ends the run with UC_ERR_EXCEPTION at its own
 * address. */
static uc_err run_word(uint32_t insn)
{
    uc_engine *uc;
    uint64_t pc = 0;
    uc_err err;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    arm_write_le32(uc, code_start, insn);
    err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);
    if (err != UC_ERR_OK) {
        OK(uc_reg_read(uc, UC_ARM64_REG_PC, &pc));
        TEST_CHECK(pc == code_start);
    }
    OK(uc_close(uc));
    return err;
}

/* FMOV (vector, immediate) of a half-precision value has op 0; with op 1
 * it ran as FMOV. */
static void test_arm64_fmov_half_op(void)
{
    OK(run_word(0x0f03fe02)); /* fmov v2.4h, #1.0 */
    TEST_CHECK(run_word(0x2f03fe02) == UC_ERR_EXCEPTION);
    TEST_CHECK(run_word(0x6f00fdb4) == UC_ERR_EXCEPTION);
}

/* The half-precision FMAXV, FMINV, FMAXNMV and FMINNMV have size bit 0
 * clear; with it set they ran as the half-precision forms. */
static void test_arm64_across_lanes_half_size(void)
{
    OK(run_word(0x0e30f820)); /* fmaxv h0, v1.4h */
    OK(run_word(0x4eb0c883)); /* fminnmv h3, v4.8h */
    TEST_CHECK(run_word(0x0e70f820) == UC_ERR_EXCEPTION);
    TEST_CHECK(run_word(0x4ef0c883) == UC_ERR_EXCEPTION);
    TEST_CHECK(run_word(0x0ef0f90e) == UC_ERR_EXCEPTION);
}

TEST_LIST = {{"test_arm64_fmov_half_op", test_arm64_fmov_half_op},
             {"test_arm64_across_lanes_half_size",
              test_arm64_across_lanes_half_size},
             {NULL, NULL}};
