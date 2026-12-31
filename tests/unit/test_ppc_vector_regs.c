/* Modified by NeverD contributors, 2026-12-31: use the guest MSR width. */
/* Original PPC vector register regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_word.h"

/* The register API had no AltiVec or VSX registers. A vector register is
 * two uint64_t, the least significant doubleword first, as for x86 XMM
 * and AArch64 Q registers. */

static const uint64_t code_start = 0x10000;

static uc_engine *open_ppc(uc_mode mode, int model, const char *code,
                           size_t len)
{
    uc_engine *uc;
    uint64_t msr;

    OK(uc_open(UC_ARCH_PPC, mode | UC_MODE_BIG_ENDIAN, &uc));
    if (model >= 0) {
        OK(uc_ctl_set_cpu_model(uc, model));
    }
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    msr = read_word(uc, UC_PPC_REG_MSR);
    msr |= (1u << 25) | (1u << 23) | (1u << 13); /* VEC, VSX, FP */
    write_word(uc, UC_PPC_REG_MSR, msr, wide_words(UC_ARCH_PPC, mode));
    return uc;
}

/* vor 6, 5, 5 copies V5; vspltb 7, 5, 15 splats element 15, the low byte
 * of the first doubleword. */
static void test_ppc_altivec_registers(void)
{
    uc_engine *uc = open_ppc(UC_MODE_PPC32, -1,
                             "\x10\xc5\x2c\x84\x10\xef\x2a\x0c", 8);
    uint64_t v5[2] = {0x0011223344556677ULL, 0x8899aabbccddeeffULL};
    uint64_t v6[2] = {0, 0}, v7[2] = {0, 0};

    OK(uc_reg_write(uc, UC_PPC_REG_V5, v5));
    OK(uc_emu_start(uc, code_start, code_start + 8, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_V6, v6));
    OK(uc_reg_read(uc, UC_PPC_REG_V7, v7));
    TEST_CHECK(v6[0] == v5[0] && v6[1] == v5[1]);
    TEST_MSG("v6 %016" PRIx64 " %016" PRIx64, v6[1], v6[0]);
    TEST_CHECK(v7[0] == 0x7777777777777777ULL &&
               v7[1] == 0x7777777777777777ULL);
    TEST_MSG("v7 %016" PRIx64 " %016" PRIx64, v7[1], v7[0]);
    OK(uc_close(uc));
}

/* VSCR keeps NJ and SAT; vaddsbs 8, 9, 10 saturating sets SAT. VRSAVE
 * reads back. */
static void test_ppc_vscr_vrsave(void)
{
    uc_engine *uc = open_ppc(UC_MODE_PPC32, -1, "\x11\x09\x53\x00", 4);
    uint32_t vscr = 0x00010001, vrsave = 0xdeadbeef, out = 0;
    uint64_t big[2] = {0x7f7f7f7f7f7f7f7fULL, 0x7f7f7f7f7f7f7f7fULL};

    OK(uc_reg_write(uc, UC_PPC_REG_VSCR, &vscr));
    OK(uc_reg_read(uc, UC_PPC_REG_VSCR, &out));
    TEST_CHECK(out == 0x00010001);
    TEST_MSG("vscr 0x%08x", out);
    OK(uc_reg_write(uc, UC_PPC_REG_VRSAVE, &vrsave));
    OK(uc_reg_read(uc, UC_PPC_REG_VRSAVE, &out));
    TEST_CHECK(out == 0xdeadbeef);

    vscr = 0;
    OK(uc_reg_write(uc, UC_PPC_REG_VSCR, &vscr));
    OK(uc_reg_write(uc, UC_PPC_REG_V9, big));
    OK(uc_reg_write(uc, UC_PPC_REG_V10, big));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_VSCR, &out));
    TEST_CHECK(out == 0x00000001);
    TEST_MSG("vscr after saturating 0x%08x", out);
    OK(uc_close(uc));
}

/* On POWER9, xxlor 4, 3, 3 copies VS3, whose high doubleword is FPR3. */
static void test_ppc_vsx_registers(void)
{
    uc_engine *uc = open_ppc(UC_MODE_PPC64, UC_CPU_PPC64_POWER9_V2_0,
                             "\xf0\x83\x1c\x90", 4);
    uint64_t vs3[2] = {0x0123456789abcdefULL, 0x3ff0000000000000ULL};
    uint64_t vs4[2] = {0, 0}, f3 = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_VS3, vs3));
    OK(uc_reg_read(uc, UC_PPC_REG_FPR3, &f3));
    TEST_CHECK(f3 == 0x3ff0000000000000ULL);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_VS4, vs4));
    TEST_CHECK(vs4[0] == vs3[0] && vs4[1] == vs3[1]);
    TEST_MSG("vs4 %016" PRIx64 " %016" PRIx64, vs4[1], vs4[0]);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_ppc_altivec_registers", test_ppc_altivec_registers},
             {"test_ppc_vscr_vrsave", test_ppc_vscr_vrsave},
             {"test_ppc_vsx_registers", test_ppc_vsx_registers},
             {NULL, NULL}};
