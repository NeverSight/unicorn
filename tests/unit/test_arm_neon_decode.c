/* Original ARM NEON decoding regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
/* Modified by NeverD contributors, 2026-12-31: NEON register offsets. */
/* Modified by NeverD contributors, 2026-12-31: signed RDM lanes. */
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

/* Keep untouched D registers next to the destinations. The low word of
 * a D register is not always the start of the register in host memory. */
static void test_arm_neon_register_offsets(void)
{
    const uint32_t code[] = {
        0xf4a01c6f, /* vld1.16 {d1[], d2[]}, [r0] */
        0xf281445f, /* vmov.i32 q2, #0x1f0000 */
        0xeec71b10, /* vdup.8 d7, r1 */
        0xf3baac62, /* vdup.16 q5, d18[2] */
        0xf22ed80f, /* vadd.i32 d13, d14, d15 */
        0xf4e0004f, /* vld1.8 {d16[2]}, [r0] */
        0xf4c2144f, /* vst1.16 {d17[1]}, [r2] */
        0xf4e04c8f, /* vld1.32 {d20[]}, [r0] */
    };
    const uint32_t cpacr = 0xf << 20, fpexc = 0x40000000;
    const uint32_t data = (uint32_t)code_start + 0x800;
    const uint32_t value = 0xad, store = data + 4;
    uint64_t expected[22], actual;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A15));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    arm_write_words(uc, code_start, code, sizeof(code) / sizeof(code[0]));
    arm_write_le64(uc, data, UINT64_C(0xaabbccdd89abcdef));
    OK(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &cpacr));
    OK(uc_reg_write(uc, UC_ARM_REG_FPEXC, &fpexc));
    OK(uc_reg_write(uc, UC_ARM_REG_R0, &data));
    OK(uc_reg_write(uc, UC_ARM_REG_R1, &value));
    OK(uc_reg_write(uc, UC_ARM_REG_R2, &store));
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        expected[i] = UINT64_C(0x1122334455667788) + i;
        OK(uc_reg_write(uc, UC_ARM_REG_D0 + i, &expected[i]));
    }

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));

    expected[1] = expected[2] = UINT64_C(0xcdefcdefcdefcdef);
    expected[4] = expected[5] = UINT64_C(0x001f0000001f0000);
    expected[7] = UINT64_C(0xadadadadadadadad);
    expected[10] = expected[11] = UINT64_C(0x3344334433443344);
    expected[13] = UINT64_C(0x22446688aaccef2d);
    expected[16] = UINT64_C(0x1122334455ef7798);
    expected[20] = UINT64_C(0x89abcdef89abcdef);
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        OK(uc_reg_read(uc, UC_ARM_REG_D0 + i, &actual));
        TEST_CHECK(actual == expected[i]);
        TEST_MSG("d%u", i);
    }
    TEST_CHECK(arm_read_le64(uc, data) == UINT64_C(0xaabb556689abcdef));
    OK(uc_close(uc));
}

/* A half-way product rounds toward positive infinity. Starting at -1,
 * the add reaches zero and the subtract stays at -1. */
static void test_arm_neon_rdm_rounding(void)
{
    static const char code[] =
        "\x10\x3b\x12\xf3"  // vqrdmlah.s16 d3, d2, d0
        "\x10\x3c\x12\xf3"  // vqrdmlsh.s16 d3, d2, d0
        "\x10\x3b\x22\xf3"  // vqrdmlah.s32 d3, d2, d0
        "\x10\x3c\x22\xf3"; // vqrdmlsh.s32 d3, d2, d0
    const uint64_t one[] = {UINT64_C(0x0001000100010001),
                            UINT64_C(0x0000000100000001)};
    const uint64_t half[] = {UINT64_C(0x4000400040004000),
                             UINT64_C(0x4000000040000000)};
    uint32_t cpacr = 0xf << 20, fpexc = 1u << 30;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_MAX));
    OK(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &cpacr));
    OK(uc_reg_write(uc, UC_ARM_REG_FPEXC, &fpexc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, sizeof(code) - 1));
    for (unsigned i = 0; i < 4; ++i) {
        uint64_t pc = code_start + 4 * i, dst = UINT64_MAX;
        uint32_t fpscr = 0;

        OK(uc_reg_write(uc, UC_ARM_REG_FPSCR, &fpscr));
        OK(uc_reg_write(uc, UC_ARM_REG_D0, &one[i / 2]));
        OK(uc_reg_write(uc, UC_ARM_REG_D2, &half[i / 2]));
        OK(uc_reg_write(uc, UC_ARM_REG_D3, &dst));
        OK(uc_emu_start(uc, pc, pc + 4, 0, 0));
        OK(uc_reg_read(uc, UC_ARM_REG_D3, &dst));
        OK(uc_reg_read(uc, UC_ARM_REG_FPSCR, &fpscr));
        TEST_CHECK(dst == (i & 1 ? UINT64_MAX : 0));
        TEST_CHECK(!(fpscr & (1u << 27)));
    }
    OK(uc_close(uc));
}

TEST_LIST = {{"test_arm_neon_vqdmull_u", test_arm_neon_vqdmull_u},
             {"test_arm_neon_vmul_float_op", test_arm_neon_vmul_float_op},
             {"test_arm_neon_register_offsets",
              test_arm_neon_register_offsets},
             {"test_arm_neon_rdm_rounding", test_arm_neon_rdm_rounding},
             {NULL, NULL}};
