/* Original s390x compare-and-trap and VREP regression, NeverD
 * contributors, 2026-12-23. Licensed under the same terms as the Unicorn
 * unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
static int hook_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    OK(uc_emu_stop(uc));
}

static uc_engine *open_with(const uint8_t *code, size_t len)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t cr0 = 0x60000;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    OK(uc_reg_write(uc, UC_S390X_REG_CR0, &cr0));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    return uc;
}

/* CLFIT and CLGIT compare with the 16-bit immediate zero-extended; it was
 * sign-extended to 32 bits first, so 0xba5f compared as 0xffffba5f. */
static void test_s390x_compare_logical_trap(void)
{
    static const uint8_t clfit[] = {0xec, 0x10, 0xba, 0x5f, 0x80, 0x73};
    static const uint8_t clgit[] = {0xec, 0x10, 0xba, 0x5f, 0x80, 0x71};
    static const uint8_t *const codes[] = {clfit, clgit};

    for (int i = 0; i < 2; i++) {
        uc_engine *uc = open_with(codes[i], 6);
        uint64_t r1 = 0xba5f;

        OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
        OK(uc_emu_start(uc, code_start, code_start + 6, 0, 0));
        /* equal: the trap is a data exception */
        TEST_CHECK(hook_count == 1);
        TEST_MSG("%d: hooks %d", i, hook_count);
        OK(uc_close(uc));
    }
}

/* VREP's 16-bit element index was truncated to 8 bits, so index 256
 * replicated element 0 instead of raising a specification exception. */
static void test_s390x_vrep_index(void)
{
    static const uint8_t bad[] = {0xe7, 0x13, 0x01, 0x00, 0x00, 0x4d};
    static const uint8_t good[] = {0xe7, 0x13, 0x00, 0x03, 0x00, 0x4d};
    uc_engine *uc;
    uint64_t hi = 0x0011223344556677ULL, lo = 0x8899aabbccddeeffULL;

    uc = open_with(bad, sizeof(bad));
    OK(uc_emu_start(uc, code_start, code_start + 6, 0, 0));
    TEST_CHECK(hook_count == 1);
    OK(uc_close(uc));

    uc = open_with(good, sizeof(good));
    OK(uc_reg_write(uc, UC_S390X_REG_F3, &hi));
    OK(uc_reg_write(uc, UC_S390X_REG_F3_HI, &lo));
    OK(uc_emu_start(uc, code_start, code_start + 6, 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_F1, &hi));
    OK(uc_reg_read(uc, UC_S390X_REG_F1_HI, &lo));
    TEST_CHECK(hook_count == 0 && hi == 0x3333333333333333ULL &&
               lo == 0x3333333333333333ULL);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_compare_logical_trap", test_s390x_compare_logical_trap},
             {"test_s390x_vrep_index", test_s390x_vrep_index},
             {NULL, NULL}};
