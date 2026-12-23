/* Original SPARC64 register condition regression, NeverD contributors,
 * 2026-12-22. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* BPr, MOVr and FMOVr test a register against zero; the rcond values 000
 * and 100 are reserved, and BPr has a zero in bit 28. The translator
 * looked reserved values up in a table without entries for them and
 * crashed the host process. They are illegal instructions now. */

static const uint64_t code_start = 0x10000;

static uc_err run_word(uint32_t word, uint64_t g1, uint64_t until,
                       uint64_t *g2)
{
    uc_engine *uc;
    uint8_t code[16] = {0};
    uc_err err;

    for (int i = 0; i < 4; i++) {
        code[i] = (uint8_t)(word >> (24 - 8 * i));
    }
    /* nop in the delay slot and at the branch target; between them an
     * illtrap, which a branch not taken runs into */
    code[4] = code[12] = 0x01;
    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_SPARC_REG_G1, &g1));
    err = uc_emu_start(uc, code_start, until, 0, 0);
    OK(uc_reg_read(uc, UC_SPARC_REG_G2, g2));
    OK(uc_close(uc));
    return err;
}

/* brz %g1, .+12: rcond 001, disp16 3 */
#define BRZ 0x02c84003u
#define RCOND_MASK (7u << 25)

static void test_sparc64_bpr_rcond(void)
{
    uint64_t g2 = 0;

    /* taken: the delay slot, then the target */
    TEST_CHECK(run_word(BRZ, 0, code_start + 12, &g2) == UC_ERR_OK);
    TEST_CHECK(run_word(BRZ, 1, code_start + 12, &g2) != UC_ERR_OK);
    /* rcond 000 and 100, and bit 28 set */
    TEST_CHECK(run_word(BRZ & ~RCOND_MASK, 0, code_start + 12, &g2) ==
               UC_ERR_INSN_INVALID);
    TEST_CHECK(run_word((BRZ & ~RCOND_MASK) | 4u << 25, 0, code_start + 12,
                        &g2) == UC_ERR_INSN_INVALID);
    TEST_CHECK(run_word(BRZ | 1u << 28, 0, code_start + 12, &g2) ==
               UC_ERR_INSN_INVALID);
}

/* movrz %g1, 5, %g2: rcond 001 */
#define MOVRZ 0x85786405u

static void test_sparc64_movr_rcond(void)
{
    uint64_t g2 = 0;

    TEST_CHECK(run_word(MOVRZ, 0, code_start + 4, &g2) == UC_ERR_OK);
    TEST_CHECK(g2 == 5);
    g2 = 0;
    TEST_CHECK(run_word(MOVRZ & ~(7u << 10), 0, code_start + 4, &g2) ==
               UC_ERR_INSN_INVALID);
    TEST_CHECK(run_word((MOVRZ & ~(7u << 10)) | 4u << 10, 0, code_start + 4,
                        &g2) == UC_ERR_INSN_INVALID);
    TEST_CHECK(g2 == 0);
}

TEST_LIST = {{"test_sparc64_bpr_rcond", test_sparc64_bpr_rcond},
             {"test_sparc64_movr_rcond", test_sparc64_movr_rcond},
             {NULL, NULL}};
