/* Original AArch64 LDRAA/LDRAB regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

/* LDRAA and LDRAB authenticate their base address with a modifier of zero.
 * They used SP instead, so a pointer signed with a zero modifier failed to
 * authenticate, and its load faulted, whenever SP was not zero. */

static const uint64_t code_start = 0x10000;
static const uint64_t data_start = 0x20000;
static const uint64_t data_value = 0x1122334455667788ULL;

#define PACDZA_X0 0xdac12be0u
#define PACDZB_X0 0xdac12fe0u
#define PACDA_X0_SP 0xdac10be0u
#define LDRAA_X1_X0 0xf8200401u
#define LDRAB_X1_X0 0xf8a00401u
#define LDRAA_X1_X0_WB 0xf8200c01u

static void cp_write(uc_engine *uc, const uint32_t id[5], uint64_t value,
                     bool keep)
{
    uc_arm64_cp_reg reg = {.op0 = id[0], .op1 = id[1], .crn = id[2],
                           .crm = id[3], .op2 = id[4], .val = 0};
    if (keep) {
        OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &reg));
    }
    reg.val |= value;
    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &reg));
}

/* The data keys are enabled at EL1, as in the PAuth tests of test_arm64. */
static uc_engine *open_pauth(void)
{
    static const uint32_t scr_el3[5] = {3, 6, 1, 1, 0};
    static const uint32_t hcr_el2[5] = {3, 4, 1, 1, 0};
    static const uint32_t sctlr_el1[5] = {3, 0, 1, 0, 0};
    static const uint32_t apdakeylo[5] = {3, 0, 2, 2, 0};
    static const uint32_t apdakeyhi[5] = {3, 0, 2, 2, 1};
    static const uint32_t apdbkeylo[5] = {3, 0, 2, 2, 2};
    static const uint32_t apdbkeyhi[5] = {3, 0, 2, 2, 3};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x1000, UC_PROT_ALL));
    arm_write_le64(uc, data_start + 0x100, data_value);
    /* NS, RW and API; API; EnDA and EnDB */
    cp_write(uc, scr_el3, 1ULL | (1ULL << 10) | (1ULL << 17), true);
    cp_write(uc, hcr_el2, 1ULL << 41, true);
    cp_write(uc, sctlr_el1, (1ULL << 27) | (1ULL << 13), true);
    cp_write(uc, apdakeylo, 0xaaaaaaaaaaaaaaaaULL, false);
    cp_write(uc, apdakeyhi, 0xbbbbbbbbbbbbbbbbULL, false);
    cp_write(uc, apdbkeylo, 0xeeeeeeeeeeeeeeeeULL, false);
    cp_write(uc, apdbkeyhi, 0xffffffffffffffffULL, false);
    return uc;
}

/* Signs data_start + 0x100 in x0, then loads through it. */
static uc_err sign_and_load(uint32_t sign, uint32_t load, uint64_t sp,
                            uint64_t *x0, uint64_t *x1)
{
    uint32_t code[2] = {sign, load};
    uc_engine *uc = open_pauth();
    uint64_t addr = data_start + 0x100;
    uc_err err;

    *x1 = 0;
    arm_write_words(uc, code_start, code, sizeof(code) / sizeof(*code));
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, &addr));
    OK(uc_reg_write(uc, UC_ARM64_REG_SP, &sp));
    err = uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0);
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, x0));
    OK(uc_reg_read(uc, UC_ARM64_REG_X1, x1));
    OK(uc_close(uc));
    return err;
}

static void test_arm64_ldraa_ldrab_zero_modifier(void)
{
    uint64_t sps[] = {0, 0x8000};
    uint64_t x0, x1;

    for (int i = 0; i < 2; i++) {
        OK(sign_and_load(PACDZA_X0, LDRAA_X1_X0, sps[i], &x0, &x1));
        TEST_CHECK(x1 == data_value);
        TEST_MSG("ldraa with sp 0x%llx", (unsigned long long)sps[i]);
        OK(sign_and_load(PACDZB_X0, LDRAB_X1_X0, sps[i], &x0, &x1));
        TEST_CHECK(x1 == data_value);
        TEST_MSG("ldrab with sp 0x%llx", (unsigned long long)sps[i]);
    }
}

/* A pointer signed with SP as its modifier does not authenticate when SP
 * is not zero: the authenticated address is invalid and the load faults. */
static void test_arm64_ldraa_sp_signed_fails(void)
{
    uint64_t x0, x1;

    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  sign_and_load(PACDA_X0_SP, LDRAA_X1_X0, 0x8000, &x0, &x1));
}

/* With writeback, the base register receives the authenticated address
 * plus the offset, here 0. */
static void test_arm64_ldraa_writeback(void)
{
    uint64_t x0, x1;

    OK(sign_and_load(PACDZA_X0, LDRAA_X1_X0_WB, 0x8000, &x0, &x1));
    TEST_CHECK(x1 == data_value);
    TEST_CHECK(x0 == data_start + 0x100);
    TEST_MSG("x0 = 0x%llx", (unsigned long long)x0);
}

TEST_LIST = {{"test_arm64_ldraa_ldrab_zero_modifier",
              test_arm64_ldraa_ldrab_zero_modifier},
             {"test_arm64_ldraa_sp_signed_fails",
              test_arm64_ldraa_sp_signed_fails},
             {"test_arm64_ldraa_writeback", test_arm64_ldraa_writeback},
             {NULL, NULL}};
