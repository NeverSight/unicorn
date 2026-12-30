/* Original ARM indexed VCMLA regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

/* VCMLA by element with a D register destination (Q=0) wrote a whole
 * 128-bit segment: it also overwrote the next D register. The F16 form
 * shares the fix but needs FP16 arithmetic, which no AArch32 model here
 * has. */

static const uint64_t code_start = 0x1000;

static void run_vcmla(bool thumb, uint32_t insn, uint64_t d[32])
{
    static const uint32_t cpacr = 0x00f00000, fpexc = 0x40000000;
    uc_engine *uc;
    uint32_t fpscr = 0;

    OK(uc_open(UC_ARCH_ARM, thumb ? UC_MODE_THUMB : UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_MAX));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    arm_write_le32(uc, code_start, insn);
    OK(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &cpacr));
    OK(uc_reg_write(uc, UC_ARM_REG_FPEXC, &fpexc));
    OK(uc_reg_write(uc, UC_ARM_REG_FPSCR, &fpscr));
    for (int i = 0; i < 32; i++) {
        OK(uc_reg_write(uc, UC_ARM_REG_D0 + i, &d[i]));
    }
    OK(uc_emu_start(uc, code_start | (thumb ? 1 : 0), code_start + 4, 0, 1));
    for (int i = 0; i < 32; i++) {
        OK(uc_reg_read(uc, UC_ARM_REG_D0 + i, &d[i]));
    }
    OK(uc_close(uc));
}

static void initial(uint64_t d[32])
{
    for (int i = 0; i < 32; i++) {
        d[i] = 0x3f8000003f800000ULL;
    }
    d[0] = 0x400000003f800000ULL;
    d[1] = 0x4040000040400000ULL;
    d[9] = 0x40a0000040a00000ULL;
    d[14] = 0x40c0000040c00000ULL;
    d[15] = 0x40e0000040e00000ULL;
}

/* Expected results follow the Arm pseudocode. */
static void test_arm_vcmla_f32_d_form(void)
{
    uint64_t d[32];

    /* A32 vcmla.f32 d0, d13, d2[0], #0 */
    initial(d);
    run_vcmla(false, 0xfe8d0802, d);
    TEST_CHECK(d[0] == 0x4040000040000000ULL);
    TEST_CHECK(d[1] == 0x4040000040400000ULL);
    TEST_MSG("d1 0x%016llx", (unsigned long long)d[1]);

    /* T32 vcmla.f32 d14, d9, d0[0], #270 */
    initial(d);
    run_vcmla(true, 0xe800feb9, d);
    TEST_CHECK(d[14] == 0x3f80000041800000ULL);
    TEST_CHECK(d[15] == 0x40e0000040e00000ULL);
    TEST_MSG("d15 0x%016llx", (unsigned long long)d[15]);
}

TEST_LIST = {{"test_arm_vcmla_f32_d_form", test_arm_vcmla_f32_d_form},
             {NULL, NULL}};
