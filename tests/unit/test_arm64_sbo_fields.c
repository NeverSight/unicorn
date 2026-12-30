/* Original AArch64 should-be-one field regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

static const uint64_t code_start = 0x10000;
static const uint64_t data_start = 0x20000;
static int undef_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    if (intno == 1) { /* EXCP_UDEF */
        undef_count++;
    }
    OK(uc_emu_stop(uc));
}

/* Runs one instruction; returns whether it raised an undefined
 * instruction exception. */
static int undefined(uint32_t insn)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t x1 = data_start, x2 = 3;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x1000, UC_PROT_ALL));
    arm_write_le32(uc, code_start, insn);
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &x1));
    OK(uc_reg_write(uc, UC_ARM64_REG_X2, &x2));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    undef_count = 0;
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_close(uc));
    return undef_count;
}

/* LDAR and STLR, LDLAR and STLLR included, have Rs and Rt2 fields that
 * should be ones; other values ran as the instruction. */
static void test_arm64_ldar_stlr_fields(void)
{
    TEST_CHECK(!undefined(0x88dffc20)); /* ldar w0, [x1] */
    TEST_CHECK(!undefined(0x889ffc20)); /* stlr w0, [x1] */
    TEST_CHECK(!undefined(0x08dffc20)); /* ldarb w0, [x1] */
    TEST_CHECK(undefined(0x88c0fc20));  /* ldar, Rs = 0 */
    TEST_CHECK(undefined(0x88dfb020));  /* ldar, Rt2 = 12 */
    TEST_CHECK(undefined(0x8883b020));  /* stlr, Rs = 3, Rt2 = 12 */
    TEST_CHECK(undefined(0x489efc20));  /* stlrh, Rs = 30 */
}

/* SMULH and UMULH have an Ra field that should be ones. */
static void test_arm64_mulh_ra(void)
{
    TEST_CHECK(!undefined(0x9b427c20)); /* smulh x0, x1, x2 */
    TEST_CHECK(!undefined(0x9bc27c20)); /* umulh x0, x1, x2 */
    TEST_CHECK(undefined(0x9b423820));  /* smulh, Ra = 14 */
    TEST_CHECK(undefined(0x9bc20020));  /* umulh, Ra = 0 */
}

TEST_LIST = {{"test_arm64_ldar_stlr_fields", test_arm64_ldar_stlr_fields},
             {"test_arm64_mulh_ra", test_arm64_mulh_ra},
             {NULL, NULL}};
