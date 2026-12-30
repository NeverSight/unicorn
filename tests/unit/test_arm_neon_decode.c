/* Original ARM NEON decoding regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

static const uint64_t code_start = 0x10000;
static int undef_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    if (intno == 1) { /* EXCP_UDEF */
        undef_count++;
    }
    OK(uc_emu_stop(uc));
}

static int undefined(uint32_t insn)
{
    uc_engine *uc;
    uc_hook hook;
    uint32_t cpacr = 0, fpexc = 0x40000000;
    uc_err err;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A15));
    /* Enable VFP and NEON: CPACR full access to cp10 and cp11, FPEXC.EN */
    OK(uc_reg_read(uc, UC_ARM_REG_C1_C0_2, &cpacr));
    cpacr |= 0xf << 20;
    OK(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &cpacr));
    OK(uc_reg_write(uc, UC_ARM_REG_FPEXC, &fpexc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    arm_write_le32(uc, code_start, insn);
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    undef_count = 0;
    /* An undefined instruction ends the run with UC_ERR_INSN_INVALID. */
    err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);
    TEST_CHECK(err == UC_ERR_OK || err == UC_ERR_INSN_INVALID);
    OK(uc_close(uc));
    return err == UC_ERR_INSN_INVALID || undef_count;
}

/* VQDMULL is signed only: with U set the encoding is undefined, as for
 * VQDMLAL and VQDMLSL, but it ran as VQDMULL. */
static void test_arm_neon_vqdmull_u(void)
{
    TEST_CHECK(!undefined(0xf2a2cda4)); /* vqdmull.s32 q6, d18, d20 */
    TEST_CHECK(undefined(0xf3a2cda4));  /* the same with U set */
    TEST_CHECK(undefined(0xf3e2cd24));
    TEST_CHECK(undefined(0xf3a2c9a4));  /* VQDMLAL with U set, as before */
}

/* VMUL (floating-point) has no encoding with size bit 1 set, unlike VMLA
 * and VMLS, whose op it is; it ran as VMUL. */
static void test_arm_neon_vmul_float_op(void)
{
    TEST_CHECK(!undefined(0xf3470d9e)); /* vmul.f32 d16, d23, d14 */
    TEST_CHECK(undefined(0xf3670d9e));  /* the same with size bit 1 set */
    TEST_CHECK(!undefined(0xf2670d9e)); /* vmls.f32 d16, d23, d14 */
}

TEST_LIST = {{"test_arm_neon_vqdmull_u", test_arm_neon_vqdmull_u},
             {"test_arm_neon_vmul_float_op", test_arm_neon_vmul_float_op},
             {NULL, NULL}};
