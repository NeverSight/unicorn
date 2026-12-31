/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original MIPS64 SRAV regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

/* SRAV shifts the low word of rt and sign-extends the result, as every
 * 32-bit operation does on MIPS64. It shifted all 64 bits of rt, so an
 * operand that was not a sign-extended word gave a result that was not
 * one either. */

static const uint64_t code_start = 0x10000;

static uint64_t srav(uint64_t rt, uint64_t rs)
{
    uc_engine *uc;
    /* srav v0, a1, a0 */
    uint32_t insn = 0x00851007;
    uint64_t v0 = 0;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le32(uc, code_start, insn);
    OK(uc_reg_write(uc, UC_MIPS_REG_A0, &rs));
    OK(uc_reg_write(uc, UC_MIPS_REG_A1, &rt));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 1));
    OK(uc_reg_read(uc, UC_MIPS_REG_V0, &v0));
    OK(uc_close(uc));
    return v0;
}

static void test_mips64_srav_sign_extends(void)
{
    uint64_t r;

    r = srav(0xaa473c6fdabd6562ULL, 0);
    TEST_CHECK(r == 0xffffffffdabd6562ULL);
    TEST_MSG("srav by 0: 0x%016llx", (unsigned long long)r);
    r = srav(0x0000000180000000ULL, 4);
    TEST_CHECK(r == 0xfffffffff8000000ULL);
    TEST_MSG("srav by 4: 0x%016llx", (unsigned long long)r);
    /* A sign-extended operand: the same result as before. */
    r = srav(0xffffffff80000000ULL, 31);
    TEST_CHECK(r == 0xffffffffffffffffULL);
    TEST_MSG("srav by 31: 0x%016llx", (unsigned long long)r);
}

TEST_LIST = {{"test_mips64_srav_sign_extends", test_mips64_srav_sign_extends},
             {NULL, NULL}};
