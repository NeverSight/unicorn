/* Original SPARC state regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A new engine does not reset its CPU, so its condition codes must be
 * valid without one. Reading the PSR, or running an instruction that
 * reads the carry, used to call a missing routine. Runs stop where
 * they should. */

/* SPARC64 pages are 8 KiB. */
static const uint64_t code_start = 0x10000;

#define PSR_IMPL_VER 0xff000000u
#define PSR_ICC 0x00f00000u
#define PSR_CARRY 0x00100000u

/* addx %o0, %g6, %i0 */
static const char addx[] = "\xb0\x42\x00\x06";
/* subx %o0, %g6, %i0 */
static const char subx[] = "\xb0\x62\x00\x06";

static uint32_t run32(const char *code, const uint32_t *psr)
{
    uc_engine *uc;
    uint32_t o0 = 5, g6 = 7, i0 = 0;

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, 4));
    if (psr) {
        OK(uc_reg_write(uc, UC_SPARC_REG_PSR, psr));
    }
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    OK(uc_reg_write(uc, UC_SPARC_REG_G6, &g6));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_SPARC_REG_I0, &i0));
    OK(uc_close(uc));
    return i0;
}

static void test_sparc32_fresh_carry(void)
{
    TEST_CHECK(run32(addx, NULL) == 12);
    TEST_CHECK(run32(subx, NULL) == 0xfffffffe);
}

static void test_sparc32_written_carry(void)
{
    uint32_t psr = PSR_CARRY;

    TEST_CHECK(run32(addx, &psr) == 13);
    TEST_CHECK(run32(subx, &psr) == 0xfffffffd);
}

static void test_sparc64_fresh_carry(void)
{
    uc_engine *uc;
    uint64_t o0 = 5, g6 = 7, i0 = 0;

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, addx, 4));
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    OK(uc_reg_write(uc, UC_SPARC_REG_G6, &g6));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_SPARC_REG_I0, &i0));
    TEST_CHECK(i0 == 12);
    OK(uc_close(uc));
}

/* The PSR holds more than the condition codes: the modes, the trap
 * enable and the window pointer read back as they were written. The
 * implementation and version fields are fixed. */
static void test_sparc32_psr_fields(void)
{
    uc_engine *uc;
    uint32_t psr = 0, impl, written = PSR_ICC | 0x80 | 0x40 | 0x20 | 5;

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_reg_read(uc, UC_SPARC_REG_PSR, &psr));
    impl = psr & PSR_IMPL_VER;
    TEST_CHECK((psr & PSR_ICC) == 0);
    OK(uc_reg_write(uc, UC_SPARC_REG_PSR, &written));
    OK(uc_reg_read(uc, UC_SPARC_REG_PSR, &psr));
    TEST_CHECK(psr == (impl | written));
    TEST_MSG("psr 0x%08x, expected 0x%08x", psr, impl | written);
    OK(uc_close(uc));
}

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

TEST_LIST = {{"test_sparc32_fresh_carry", test_sparc32_fresh_carry},
             {"test_sparc32_written_carry", test_sparc32_written_carry},
             {"test_sparc64_fresh_carry", test_sparc64_fresh_carry},
             {"test_sparc32_psr_fields", test_sparc32_psr_fields},
             {"test_sparc32_stop_pc", test_sparc32_stop_pc},
             {"test_sparc64_stop_pc", test_sparc64_stop_pc},
             {NULL, NULL}};
