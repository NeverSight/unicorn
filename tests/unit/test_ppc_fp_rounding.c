/* Original PPC floating-point rounding regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The single-precision instructions round the exact result once, to
 * single precision and exponent range. They used to round to double and
 * then to single, which differs at a tie or near the bottom of the range.
 * FNMADD and FNMSUB negate the rounded result, so a directed rounding
 * mode sees the sign of the sum, not of its negation. The reciprocal
 * estimate of a zero is an infinity of its sign, with ZX. */

static const uint64_t code_start = 0x10000;

#define FPSCR_FX 0x80000000u
#define FPSCR_UX 0x08000000u
#define FPSCR_ZX 0x04000000u
#define FPSCR_RN_UP 2u

static uc_engine *open_ppc(const char *code)
{
    uc_engine *uc;
    uint32_t msr;

    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, 4));
    OK(uc_reg_read(uc, UC_PPC_REG_MSR, &msr));
    msr |= 1 << 13; /* FP */
    OK(uc_reg_write(uc, UC_PPC_REG_MSR, &msr));
    return uc;
}

/* Runs the one instruction with f2, f3 and f4 set and the given FPSCR,
 * and returns f1 and the FPSCR after it. */
static uint64_t run_fp(const char *code, uint64_t f2, uint64_t f3,
                       uint64_t f4, uint32_t fpscr_in, uint32_t *fpscr_out)
{
    uc_engine *uc = open_ppc(code);
    uint64_t f1 = 0;
    uint32_t fpscr = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_FPSCR, &fpscr_in));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR2, &f2));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR3, &f3));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR4, &f4));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_FPR1, &f1));
    OK(uc_reg_read(uc, UC_PPC_REG_FPSCR, &fpscr));
    OK(uc_close(uc));
    if (fpscr_out) {
        *fpscr_out = fpscr;
    }
    return f1;
}

/* fnmadd 1, 2, 3, 4 toward +infinity: 1 * (1 + 2^-52) + 2^-60 rounds up
 * to 1 + 2^-51, and the negation follows. */
static void test_ppc_fnmadd_round_up(void)
{
    uint64_t f1 = run_fp("\xfc\x22\x20\xfe", 0x3ff0000000000000ULL,
                         0x3ff0000000000001ULL, 0x3c30000000000000ULL,
                         FPSCR_RN_UP, NULL);

    TEST_CHECK(f1 == 0xbff0000000000002ULL);
    TEST_MSG("f1 0x%016" PRIx64, f1);
}

/* fnmadds 1, 2, 3, 4 toward +infinity: -2^127 * 4 overflows single
 * precision; toward +infinity that is -FLT_MAX, negated to +FLT_MAX. */
static void test_ppc_fnmadds_overflow_round_up(void)
{
    uint64_t f1 = run_fp("\xec\x22\x20\xfe", 0xc7e0000000000000ULL,
                         0x4010000000000000ULL, 0, FPSCR_RN_UP, NULL);

    TEST_CHECK(f1 == 0x47efffffe0000000ULL);
    TEST_MSG("f1 0x%016" PRIx64, f1);
}

/* fadds 1, 2, 3: 1 + (2^-24 + 2^-60) is above the halfway point between
 * 1 and the next single, so it rounds up. Rounding to double first lands
 * on the halfway point, which then rounds to even, to 1. */
static void test_ppc_fadds_rounds_once(void)
{
    uint64_t f1 = run_fp("\xec\x22\x18\x2a", 0x3ff0000000000000ULL,
                         0x3e70000000010000ULL, 0, 0, NULL);

    TEST_CHECK(f1 == 0x3ff0000020000000ULL);
    TEST_MSG("f1 0x%016" PRIx64, f1);
}

/* fmadds 1, 2, 3, 4: 2^-127 * 1 + 2^-200 is tiny and inexact in single
 * precision, so UX is set. Rounded to double first, it is 2^-127, which
 * a single denormal holds exactly. */
static void test_ppc_fmadds_underflow(void)
{
    uint32_t fpscr = 0;
    uint64_t f1 = run_fp("\xec\x22\x20\xfa", 0x3800000000000000ULL,
                         0x3ff0000000000000ULL, 0x3370000000000000ULL, 0,
                         &fpscr);

    TEST_CHECK(f1 == 0x3800000000000000ULL);
    TEST_CHECK((fpscr & FPSCR_UX) != 0);
    TEST_MSG("f1 0x%016" PRIx64 " fpscr 0x%08x", f1, fpscr);
}

/* fres 1, 2 of -0: -infinity, with ZX. */
static void test_ppc_fres_zero(void)
{
    uint32_t fpscr = 0;
    uint64_t f1 = run_fp("\xec\x20\x10\x30", 0x8000000000000000ULL, 0, 0, 0,
                         &fpscr);

    TEST_CHECK(f1 == 0xfff0000000000000ULL);
    TEST_CHECK((fpscr & (FPSCR_FX | FPSCR_ZX)) == (FPSCR_FX | FPSCR_ZX));
    TEST_MSG("f1 0x%016" PRIx64 " fpscr 0x%08x", f1, fpscr);
}

TEST_LIST = {{"test_ppc_fnmadd_round_up", test_ppc_fnmadd_round_up},
             {"test_ppc_fnmadds_overflow_round_up",
              test_ppc_fnmadds_overflow_round_up},
             {"test_ppc_fadds_rounds_once", test_ppc_fadds_rounds_once},
             {"test_ppc_fmadds_underflow", test_ppc_fmadds_underflow},
             {"test_ppc_fres_zero", test_ppc_fres_zero},
             {NULL, NULL}};
