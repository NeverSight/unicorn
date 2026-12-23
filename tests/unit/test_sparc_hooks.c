/* Original SPARC code hook regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A code hook on a delay slot stored the translator's marker for an nPC
 * known only at run time, or one depending on the branch condition, as
 * the nPC itself: the jump was lost, so a global code hook broke every
 * function return. After a hook the block also kept its own view of the
 * condition codes, ignoring a PSR the hook wrote. */

/* SPARC64 pages are 8 KiB. */
static const uint64_t code_start = 0x10000;

static void count_calls(uc_engine *uc, uint64_t address, uint32_t size,
                        void *user_data)
{
    (*(int *)user_data)++;
}

static uc_engine *open_sparc(uc_mode mode, const char *code, size_t len)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_SPARC, mode | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    return uc;
}

static uint64_t read_reg(uc_engine *uc, uc_mode mode, int reg)
{
    if (mode & UC_MODE_SPARC64) {
        uint64_t value = 0;
        OK(uc_reg_read(uc, reg, &value));
        return value;
    }
    uint32_t value = 0;
    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void write_reg(uc_engine *uc, uc_mode mode, int reg, uint64_t value)
{
    if (mode & UC_MODE_SPARC64) {
        OK(uc_reg_write(uc, reg, &value));
    } else {
        uint32_t value32 = (uint32_t)value;
        OK(uc_reg_write(uc, reg, &value32));
    }
}

/* retl; nop (hooked); mov 1,%o1; nop; mov 2,%o2 */
static void check_return_with_hooked_slot(uc_mode mode)
{
    static const char code[] = "\x81\xc3\xe0\x08\x01\x00\x00\x00"
                               "\x92\x10\x20\x01\x01\x00\x00\x00"
                               "\x94\x10\x20\x02";
    uc_engine *uc = open_sparc(mode, code, sizeof(code) - 1);
    uc_hook hook;
    int calls = 0;

    write_reg(uc, mode, UC_SPARC_REG_O7, code_start + 8);
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, count_calls, &calls,
                   code_start + 4, code_start + 4));
    OK(uc_emu_start(uc, code_start, code_start + 0x14, 1000000, 0));
    TEST_CHECK(calls == 1);
    TEST_CHECK(read_reg(uc, mode, UC_SPARC_REG_O1) == 0);
    TEST_CHECK(read_reg(uc, mode, UC_SPARC_REG_O2) == 2);
    TEST_CHECK(read_reg(uc, mode, UC_SPARC_REG_PC) == code_start + 0x14);
    OK(uc_close(uc));
}

static void test_sparc32_return_with_hooked_slot(void)
{
    check_return_with_hooked_slot(UC_MODE_SPARC32);
}

static void test_sparc64_return_with_hooked_slot(void)
{
    check_return_with_hooked_slot(UC_MODE_SPARC64);
}

/* cmp %g1,0; be 0x10018; nop (hooked); mov 1,%o1; ba 0x1001c; nop;
 * mov 2,%o2 */
static void test_sparc32_branch_with_hooked_slot(void)
{
    static const char code[] = "\x80\xa0\x60\x00\x02\x80\x00\x05"
                               "\x01\x00\x00\x00\x92\x10\x20\x01"
                               "\x10\x80\x00\x03\x01\x00\x00\x00"
                               "\x94\x10\x20\x02";

    for (uint32_t g1 = 0; g1 < 2; g1++) {
        uc_engine *uc = open_sparc(UC_MODE_SPARC32, code, sizeof(code) - 1);
        uc_hook hook;
        int calls = 0;

        write_reg(uc, UC_MODE_SPARC32, UC_SPARC_REG_G1, g1);
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, count_calls, &calls,
                       code_start + 8, code_start + 8));
        OK(uc_emu_start(uc, code_start, code_start + 0x1c, 1000000, 0));
        TEST_CHECK(calls == 1);
        TEST_CHECK(read_reg(uc, UC_MODE_SPARC32, UC_SPARC_REG_O1) == g1);
        TEST_CHECK(read_reg(uc, UC_MODE_SPARC32, UC_SPARC_REG_O2) ==
                   (g1 ? 0 : 2));
        TEST_MSG("g1 %u", g1);
        OK(uc_close(uc));
    }
}

static void clear_carry(uc_engine *uc, uint64_t address, uint32_t size,
                        void *user_data)
{
    uint32_t psr = 0;

    OK(uc_reg_read(uc, UC_SPARC_REG_PSR, &psr));
    psr &= ~0x00100000u;
    OK(uc_reg_write(uc, UC_SPARC_REG_PSR, &psr));
}

/* subcc %g1,2,%g0 with %g1 = 1 sets the carry; the hook on
 * addx %g0,%g0,%o1 clears it. */
static void test_sparc32_hook_psr_write(void)
{
    static const char code[] = "\x80\xa0\x60\x02\x92\x40\x00\x00";
    uc_engine *uc = open_sparc(UC_MODE_SPARC32, code, sizeof(code) - 1);
    uc_hook hook;

    write_reg(uc, UC_MODE_SPARC32, UC_SPARC_REG_G1, 1);
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, clear_carry, NULL, code_start + 4,
                   code_start + 4));
    OK(uc_emu_start(uc, code_start, code_start + 8, 1000000, 0));
    TEST_CHECK(read_reg(uc, UC_MODE_SPARC32, UC_SPARC_REG_O1) == 0);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_sparc32_return_with_hooked_slot",
              test_sparc32_return_with_hooked_slot},
             {"test_sparc64_return_with_hooked_slot",
              test_sparc64_return_with_hooked_slot},
             {"test_sparc32_branch_with_hooked_slot",
              test_sparc32_branch_with_hooked_slot},
             {"test_sparc32_hook_psr_write", test_sparc32_hook_psr_write},
             {NULL, NULL}};
