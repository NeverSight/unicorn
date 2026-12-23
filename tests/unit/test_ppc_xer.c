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

/* On a 64-bit ISA 3.0 processor XER also holds OV32 and CA32. The 64-bit
 * target used the XER accessors compiled for the 32-bit one, which share
 * their names, and read the state at the 32-bit layout's offsets. */
static void test_ppc64_xer_isa300_flags(void)
{
    uc_engine *uc;
    uint32_t xer = 0x400c005a, out = 0;

    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_PPC64_POWER9_V2_0));
    OK(uc_reg_write(uc, UC_PPC_REG_XER, &xer));
    OK(uc_reg_read(uc, UC_PPC_REG_XER, &out));
    TEST_CHECK(out == 0x400c005a);
    TEST_MSG("xer 0x%08x", out);
    OK(uc_close(uc));
}

/* dadd 1, 2, 3 on POWER9: 1 + 2 in decimal64 is 3, and FPRF reads
 * positive normal. The decimal helpers were shared the same way and
 * updated FPSCR at the wrong offset. */
static void test_ppc64_dfp_fpscr(void)
{
    uc_engine *uc;
    uint64_t msr = 0, f2 = 0x2238000000000001ULL, f3 = 0x2238000000000002ULL;
    uint64_t f1 = 0;
    uint32_t fpscr = 0;

    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_PPC64_POWER9_V2_0));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, "\xec\x22\x18\x04", 4));
    OK(uc_reg_read(uc, UC_PPC_REG_MSR, &msr));
    msr |= 1 << 13; /* FP */
    OK(uc_reg_write(uc, UC_PPC_REG_MSR, &msr));
    OK(uc_reg_write(uc, UC_PPC_REG_FPSCR, &fpscr));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR2, &f2));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR3, &f3));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_FPR1, &f1));
    OK(uc_reg_read(uc, UC_PPC_REG_FPSCR, &fpscr));
    TEST_CHECK(f1 == 0x2238000000000003ULL);
    TEST_CHECK((fpscr & 0x1f000) == 0x04000);
    TEST_MSG("f1 0x%016" PRIx64 " fpscr 0x%08x", f1, fpscr);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_ppc_xer_carry_in", test_ppc_xer_carry_in},
             {"test_ppc64_xer_isa300_flags", test_ppc64_xer_isa300_flags},
             {"test_ppc64_dfp_fpscr", test_ppc64_dfp_fpscr},
             {"test_ppc_xer_summary_overflow", test_ppc_xer_summary_overflow},
             {"test_ppc_xer_carry_out", test_ppc_xer_carry_out},
             {NULL, NULL}};
