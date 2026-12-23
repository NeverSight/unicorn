/* Original SPARC state regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Runs stop where they should. */

/* SPARC64 pages are 8 KiB. */
static const uint64_t code_start = 0x10000;

/* add; nop; ba 0x10010; nop (delay slot); nop at the target; nop */
static const char branch_code[] = "\xb0\x02\x00\x06\x01\x00\x00\x00"
                                  "\x10\x80\x00\x02\x01\x00\x00\x00"
                                  "\x01\x00\x00\x00\x01\x00\x00\x00";

static uint64_t read_pc(uc_engine *uc, uc_mode mode)
{
    if (mode & UC_MODE_SPARC64) {
        uint64_t pc = 0;
        OK(uc_reg_read(uc, UC_SPARC_REG_PC, &pc));
        return pc;
    }
    uint32_t pc = 0;
    OK(uc_reg_read(uc, UC_SPARC_REG_PC, &pc));
    return pc;
}

/* A run stops before the instruction at its until address and leaves
 * the PC there. SPARC64 used to run past it forever and SPARC32 to stop
 * with the PC of the block's second instruction. The time limit only
 * keeps a failure from hanging the test. */
static void check_stop_pc(uc_mode mode)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_SPARC, mode | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, branch_code, sizeof(branch_code) - 1));
    OK(uc_emu_start(uc, code_start, code_start + 0x10, 1000000, 0));
    TEST_CHECK(read_pc(uc, mode) == code_start + 0x10);
    OK(uc_emu_start(uc, code_start, code_start + 4, 1000000, 0));
    TEST_CHECK(read_pc(uc, mode) == code_start + 4);
    OK(uc_emu_start(uc, code_start, code_start + 0x14, 1000000, 0));
    TEST_CHECK(read_pc(uc, mode) == code_start + 0x14);
    OK(uc_close(uc));
}

static void test_sparc32_stop_pc(void)
{
    check_stop_pc(UC_MODE_SPARC32);
}

static void test_sparc64_stop_pc(void)
{
    check_stop_pc(UC_MODE_SPARC64);
}

TEST_LIST = {{"test_sparc32_stop_pc", test_sparc32_stop_pc},
             {"test_sparc64_stop_pc", test_sparc64_stop_pc},
             {NULL, NULL}};
