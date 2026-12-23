/* Original MIPS translation regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Each translated instruction used to keep a temporary to the end of its
 * block, so a block of about 390 instructions ran out of them and
 * corrupted the translation. */

static const uint64_t code_start = 0x10000;

#define BLOCK_INSNS 1024

/* addiu $t0, $t0, 1 */
#define ADDIU_T0_1 0x25080001u

static void put32(uint8_t *p, uint32_t v, bool big)
{
    for (int i = 0; i < 4; i++) {
        p[big ? 3 - i : i] = (uint8_t)(v >> (8 * i));
    }
}

static void count_insn(uc_engine *uc, uint64_t address, uint32_t size,
                       void *user_data)
{
    (*(unsigned *)user_data)++;
}

static void check_long_block(uc_mode mode, bool hooked)
{
    static uint8_t code[BLOCK_INSNS * 4];
    bool big = (mode & UC_MODE_BIG_ENDIAN) != 0;
    uc_engine *uc;
    uc_hook hook;
    unsigned calls = 0;
    uint64_t t0 = 0;

    for (int i = 0; i < BLOCK_INSNS; i++) {
        put32(code + 4 * i, ADDIU_T0_1, big);
    }
    OK(uc_open(UC_ARCH_MIPS, mode, &uc));
    OK(uc_mem_map(uc, code_start, sizeof(code), UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
    if (hooked) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, count_insn, &calls, 1, 0));
    }
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    if (mode & UC_MODE_MIPS64) {
        OK(uc_reg_read(uc, UC_MIPS_REG_T0, &t0));
    } else {
        uint32_t t0_32 = 0;
        OK(uc_reg_read(uc, UC_MIPS_REG_T0, &t0_32));
        t0 = t0_32;
    }
    TEST_CHECK(t0 == BLOCK_INSNS);
    TEST_MSG("t0 = %llu", (unsigned long long)t0);
    if (hooked) {
        TEST_CHECK(calls == BLOCK_INSNS);
    }
    OK(uc_close(uc));
}

static void test_mips32_long_block(void)
{
    check_long_block(UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, false);
    check_long_block(UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, true);
}

static void test_mips64_long_block(void)
{
    check_long_block(UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN, false);
    check_long_block(UC_MODE_MIPS64 | UC_MODE_BIG_ENDIAN, true);
}

TEST_LIST = {{"test_mips32_long_block", test_mips32_long_block},
             {"test_mips64_long_block", test_mips64_long_block},
             {NULL, NULL}};
