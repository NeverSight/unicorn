/* Original PPC XER regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* QEMU keeps XER's SO, OV and CA apart from the rest of the register.
 * The register API read and wrote only the rest: a CA or SO written
 * there never reached the instructions that use it, and a CA an
 * instruction set never read back. */

static const uint64_t code_start = 0x10000;

static uc_engine *open_ppc(const char *code, size_t len)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    return uc;
}

/* adde 5, 6, 7 adds the CA written through XER. */
static void test_ppc_xer_carry_in(void)
{
    uc_engine *uc = open_ppc("\x7c\xa6\x39\x14", 4);
    uint32_t xer = 0x20000000, r6 = 1, r7 = 2, r5 = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_XER, &xer));
    OK(uc_reg_write(uc, UC_PPC_REG_6, &r6));
    OK(uc_reg_write(uc, UC_PPC_REG_7, &r7));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_5, &r5));
    TEST_CHECK(r5 == 4);
    TEST_MSG("r5 %u", r5);
    OK(uc_close(uc));
}

/* cmpwi 4, 3, 0 copies the SO written through XER into CR4. */
static void test_ppc_xer_summary_overflow(void)
{
    uc_engine *uc = open_ppc("\x2e\x03\x00\x00", 4);
    uint32_t xer = 0x80000000, r3 = 0, cr = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_XER, &xer));
    OK(uc_reg_write(uc, UC_PPC_REG_3, &r3));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_CR, &cr));
    /* CR4: EQ and SO */
    TEST_CHECK(((cr >> 12) & 0xf) == 0x3);
    TEST_MSG("cr 0x%08x", cr);
    OK(uc_close(uc));
}

/* addic 3, 4, 1 carries out of 0xffffffff, and XER reads CA back. */
static void test_ppc_xer_carry_out(void)
{
    uc_engine *uc = open_ppc("\x30\x64\x00\x01", 4);
    uint32_t xer = 0, r4 = 0xffffffff, r3 = 1;

    OK(uc_reg_write(uc, UC_PPC_REG_XER, &xer));
    OK(uc_reg_write(uc, UC_PPC_REG_4, &r4));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_3, &r3));
    OK(uc_reg_read(uc, UC_PPC_REG_XER, &xer));
    TEST_CHECK(r3 == 0);
    TEST_CHECK(xer == 0x20000000);
    TEST_MSG("xer 0x%08x", xer);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_ppc_xer_carry_in", test_ppc_xer_carry_in},
             {"test_ppc_xer_summary_overflow", test_ppc_xer_summary_overflow},
             {"test_ppc_xer_carry_out", test_ppc_xer_carry_out},
             {NULL, NULL}};
