/* Original MIPS translation regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Each translated instruction used to keep a temporary to the end of its
 * block, so a block of about 390 instructions ran out of them and
 * corrupted the translation. A code fetch that faulted during a
 * translation left state behind that crashed the next one. */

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

/* The jump goes to address 0, which is not mapped: its translation starts
 * and faults fetching the first instruction. Later translations work. */
static void test_mips_translation_after_fetch_fault(void)
{
    /* move $t9, $gp; move $t7, $ra; jalr $t9; addiu $t8, $zero, 0x10 */
    static const char code[] = "\x25\xc8\x80\x03\x25\x78\xe0\x03"
                               "\x09\xf8\x20\x03\x10\x00\x18\x24";
    uc_engine *uc;
    uint32_t t8 = 0;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code) - 1));
    uc_assert_err(UC_ERR_FETCH_UNMAPPED,
                  uc_emu_start(uc, 0x1000, (uint64_t)-1, 0, 5));
    uc_assert_err(UC_ERR_FETCH_UNMAPPED,
                  uc_emu_start(uc, 0x1004, (uint64_t)-1, 0, 5));
    OK(uc_emu_start(uc, 0x100c, 0x1010, 0, 0));
    OK(uc_reg_read(uc, UC_MIPS_REG_T8, &t8));
    TEST_CHECK(t8 == 0x10);
    OK(uc_close(uc));
}

static void on_exception(uc_engine *uc, uint32_t number, void *user_data)
{
    *(uint32_t *)user_data = number;
    OK(uc_emu_stop(uc));
}

/* CACHEE belongs to EVA, which the I7200 does not have: it is reserved. It
 * used to reach for the tags of an inter-thread communication unit that is not
 * there, and ended the host. */
static void test_nanomips_cachee(void)
{
    enum { Reserved = 20 };
    static const struct {
        const char *name, *code;
    } rows[] = {
        {"cachee 0, 65($s6)", "\x16\xa4\x41\x3a"},
        {"cachee 5, 65($s6), which loads a tag", "\xb6\xa4\x41\x3a"},
        {"cachee 9, 65($s6), which stores a tag", "\x36\xa5\x41\x3a"},
    };

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        uint32_t number = 0, pc = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32, &uc));
        OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_I7200));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        OK(uc_mem_write(uc, code_start, rows[i].code, 4));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_exception, &number, 1, 0));
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
        TEST_CHECK(number == Reserved && pc == code_start);
        TEST_MSG("%s: exception %u, PC %x", rows[i].name, number, pc);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_mips32_long_block", test_mips32_long_block},
             {"test_mips64_long_block", test_mips64_long_block},
             {"test_mips_translation_after_fetch_fault",
              test_mips_translation_after_fetch_fault},
             {"test_nanomips_cachee", test_nanomips_cachee},
             {NULL, NULL}};
