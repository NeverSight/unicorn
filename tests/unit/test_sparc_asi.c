/* Original SPARC64 alternate space regression, NeverD contributors,
 * 2026-12-22. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The twin ASIs are for 128-bit ldda and stda, which the translator
 * handles inline. ldstuba sent them to the ASI helper, whose assertion
 * that it never sees them aborted the host process. They now raise a
 * data access exception, as swapa and casa do. */

static const uint64_t code_start = 0x10000;
static const uint64_t data_start = 0x20000;

static uc_err run_word(uint32_t word, uint64_t *g2, uint8_t *byte)
{
    uc_engine *uc;
    uint8_t code[4];
    uint64_t g1 = data_start;
    uint8_t initial = 0x5a;
    uc_err err;

    for (int i = 0; i < 4; i++) {
        code[i] = (uint8_t)(word >> (24 - 8 * i));
    }
    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x2000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x2000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
    OK(uc_mem_write(uc, data_start, &initial, 1));
    OK(uc_reg_write(uc, UC_SPARC_REG_G1, &g1));
    err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);
    OK(uc_reg_read(uc, UC_SPARC_REG_G2, g2));
    OK(uc_mem_read(uc, data_start, byte, 1));
    OK(uc_close(uc));
    return err;
}

/* ldstuba [%g1] asi, %g2 */
static uint32_t ldstuba(uint32_t asi)
{
    return 3u << 30 | 2u << 25 | 0x1du << 19 | 1u << 14 | asi << 5;
}

static void test_sparc64_ldstuba_twin_asi(void)
{
    static const uint32_t twins[] = {0xe2, 0xe3, 0xea, 0xeb};
    uint64_t g2 = 0;
    uint8_t byte = 0;

    /* ASI_P: the byte comes back in %g2 and memory holds 0xff */
    TEST_CHECK(run_word(ldstuba(0x80), &g2, &byte) == UC_ERR_OK);
    TEST_CHECK(g2 == 0x5a && byte == 0xff);
    for (size_t i = 0; i < sizeof(twins) / sizeof(twins[0]); i++) {
        g2 = 0;
        TEST_CHECK(run_word(ldstuba(twins[i]), &g2, &byte) ==
                   UC_ERR_EXCEPTION);
        TEST_MSG("asi 0x%x", twins[i]);
        TEST_CHECK(g2 == 0 && byte == 0x5a);
    }
}

TEST_LIST = {{"test_sparc64_ldstuba_twin_asi", test_sparc64_ldstuba_twin_asi},
             {NULL, NULL}};
