/* Original s390x LOAD ADDRESS EXTENDED regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* LAE sets access register R1 to the ALET of the current address space.
 * It wrote access register 1 whatever R1 was, and it swapped the values of
 * the access-register and secondary-space modes. */

static const uint64_t code_start = 0x10000;

static void test_s390x_lae_access_register(void)
{
    /* lae %r3, 0x100(%r0,%r5) */
    static const uint8_t code[] = {0x51, 0x30, 0x51, 0x00};
    static const struct {
        uint64_t asc;
        uint32_t a3;
    } modes[] = {
        {0x0000000000000000ULL, 0},          /* primary */
        {0x0000400000000000ULL, 0x12345678}, /* access register: AR B2 */
        {0x0000800000000000ULL, 1},          /* secondary */
        {0x0000c00000000000ULL, 2},          /* home */
    };

    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        uc_engine *uc;
        uint64_t r5 = 0x4000, r3 = 0;
        uint64_t pswm = 0x0000000180000000ULL | modes[i].asc;
        uint32_t a1 = 0x11111111, a3 = 0xdeadbeef, a5 = 0x12345678;

        OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, code_start, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_S390X_REG_R5, &r5));
        OK(uc_reg_write(uc, UC_S390X_REG_A1, &a1));
        OK(uc_reg_write(uc, UC_S390X_REG_A3, &a3));
        OK(uc_reg_write(uc, UC_S390X_REG_A5, &a5));
        OK(uc_reg_write(uc, UC_S390X_REG_PSWM, &pswm));
        OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
        OK(uc_reg_read(uc, UC_S390X_REG_R3, &r3));
        OK(uc_reg_read(uc, UC_S390X_REG_A1, &a1));
        OK(uc_reg_read(uc, UC_S390X_REG_A3, &a3));
        TEST_CHECK(r3 == 0x4100 && a3 == modes[i].a3 && a1 == 0x11111111);
        TEST_MSG("mode %zu: r3 0x%llx a3 0x%x a1 0x%x", i,
                 (unsigned long long)r3, a3, a1);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_s390x_lae_access_register", test_s390x_lae_access_register},
             {NULL, NULL}};
