/* Modified by NeverD contributors, 2026-12-30: native status register width. */
#include "test_word.h"

/* MIPS64 Volume II 2.50: scalar ABS/NEG are arithmetic and either kind of NaN
 * signals Invalid. R6 ABS2008 is instead a pure sign-bit operation. */
static void test_scalar_sign(void)
{
    const uint64_t inputs[] = {0, 0x8000000080000000ull,
        0x3ff800003fc00000ull, 0xbff00000bf800000ull,
        0x7ff000007f800000ull, 0xfff00000ff800000ull,
        0x7ff400007fa00000ull, 0x7ff800007fc00000ull,
        0xfff40000ffa00000ull, 0xfff80000ffc00000ull};
    for (unsigned wide = 0; wide < 2; ++wide)
        for (unsigned big = 0; big < 2; ++big)
            for (unsigned r6 = 0; r6 < 2; ++r6) {
                uc_engine *uc;
                OK(uc_open(UC_ARCH_MIPS,
                    (wide ? UC_MODE_MIPS64 : UC_MODE_MIPS32) |
                    (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
                OK(uc_ctl_set_cpu_model(uc, wide ?
                    (r6 ? UC_CPU_MIPS64_I6400 : UC_CPU_MIPS64_MIPS64R2_GENERIC) :
                    (r6 ? UC_CPU_MIPS32_MIPS32R6_GENERIC : UC_CPU_MIPS32_74KF)));
                uint64_t status;
                status = read_word(uc, UC_MIPS_REG_CP0_STATUS);
                status |= 0x24000000;
                write_word(uc, UC_MIPS_REG_CP0_STATUS, status, wide);
                OK(uc_mem_map(uc, 0x10000, 4096, UC_PROT_ALL));
                for (unsigned double_fmt = 0; double_fmt < 2; ++double_fmt)
                    for (unsigned negate = 0; negate < 2; ++negate) {
                        uint32_t word = 0x46002085 | (double_fmt << 21) | (negate << 1);
                        uint64_t pc = 0x10000 + 8 * double_fmt + 4 * negate;
                        uint8_t code[4];
                        for (unsigned b = 0; b < 4; ++b)
                            code[b] = word >> (8 * (big ? 3 - b : b));
                        OK(uc_mem_write(uc, pc, code, 4));
                        for (unsigned i = 0; i < sizeof(inputs)/sizeof(inputs[0]); ++i)
                            for (unsigned enabled = 0; enabled < 2; ++enabled) {
                                uint64_t input = inputs[i], sentinel = 0x123456789abcdef0ull;
                                uint64_t sign = double_fmt ? 1ull << 63 : 1ull << 31;
                                uint64_t magnitude = input & (sign - 1);
                                bool nan = magnitude > (double_fmt ? 0x7ff0000000000000ull : 0x7f800000);
                                uint32_t csr = (r6 ? 0xc0000 : 0) | 0x1004 | (enabled ? 0x800 : 0);
                                const uint32_t initial = csr;
                                OK(uc_reg_write(uc, UC_MIPS_REG_FCSR, &csr));
                                OK(uc_reg_write(uc, UC_MIPS_REG_F4, &input));
                                OK(uc_reg_write(uc, UC_MIPS_REG_F2, &sentinel));
                                bool trap = !r6 && nan && enabled;
                                TEST_CHECK(uc_emu_start(uc, pc, pc + 4, 0, 1) ==
                                    (trap ? UC_ERR_EXCEPTION : UC_ERR_OK));
                                uint64_t result = 0;
                                OK(uc_reg_read(uc, UC_MIPS_REG_FCSR, &csr));
                                OK(uc_reg_read(uc, UC_MIPS_REG_F2, &result));
                                uint32_t expected_csr = r6 ? initial :
                                    (initial & ~0x3f000u) | (nan ? 0x10000u | (trap ? 0 : 0x40u) : 0);
                                TEST_CHECK(csr == expected_csr);
                                uint64_t expected = negate ? input ^ sign : magnitude;
                                if (!r6 && nan)
                                    expected = double_fmt ? 0x7ff7ffffffffffffull : 0x7fbfffff;
                                if (trap)
                                    TEST_CHECK(result == sentinel);
                                else if (double_fmt)
                                    TEST_CHECK(result == expected);
                                else
                                    TEST_CHECK((uint32_t)result == (uint32_t)expected);
                            }
                    }
                OK(uc_close(uc));
            }
}

/* Paired-single combines both lanes' exception conditions before either lane
 * commits. Expected bits and FCSR below come from MD00087 rev 2.50, ABS.fmt
 * and NEG.fmt; they do not call the scalar softfloat helpers. */
static void test_paired_sign(void)
{
    const uint32_t inputs[] = {0, 0x80000000, 0x3fc00000, 0xbf800000,
        0x7f800000, 0xff800000, 0x7fa00000, 0x7fc00000, 0xffa00000,
        0xffc00000, 1};
    for (unsigned wide = 0; wide < 2; ++wide)
        for (unsigned big = 0; big < 2; ++big) {
            uc_engine *uc;
            OK(uc_open(UC_ARCH_MIPS,
                (wide ? UC_MODE_MIPS64 : UC_MODE_MIPS32) |
                (big ? UC_MODE_BIG_ENDIAN : UC_MODE_LITTLE_ENDIAN), &uc));
            OK(uc_ctl_set_cpu_model(uc, wide ? UC_CPU_MIPS64_MIPS64R2_GENERIC :
                UC_CPU_MIPS32_74KF));
            uint64_t status;
            status = read_word(uc, UC_MIPS_REG_CP0_STATUS);
            status |= 0x24000000;
            write_word(uc, UC_MIPS_REG_CP0_STATUS, status, wide);
            OK(uc_mem_map(uc, 0x10000, 4096, UC_PROT_ALL));
            for (unsigned negate = 0; negate < 2; ++negate) {
                uint32_t word = 0x46c02085 | (negate << 1);
                uint64_t pc = 0x10000 + 4 * negate;
                uint8_t code[4];
                for (unsigned b = 0; b < 4; ++b)
                    code[b] = word >> (8 * (big ? 3 - b : b));
                OK(uc_mem_write(uc, pc, code, 4));
                for (unsigned lo = 0; lo < sizeof(inputs)/sizeof(inputs[0]); ++lo)
                    for (unsigned hi = 0; hi < sizeof(inputs)/sizeof(inputs[0]); ++hi)
                        for (unsigned enabled = 0; enabled < 2; ++enabled) {
                            TEST_CASE_("wide=%u big=%u negate=%u lo=%u hi=%u enabled=%u",
                                wide, big, negate, lo, hi, enabled);
                            uint64_t input = ((uint64_t)inputs[hi] << 32) | inputs[lo];
                            uint64_t sentinel = 0x123456789abcdef0ull, expected = 0;
                            bool nan = false;
                            for (unsigned lane = 0; lane < 2; ++lane) {
                                uint32_t x = lane ? inputs[hi] : inputs[lo];
                                bool lane_nan = (x & 0x7fffffff) > 0x7f800000;
                                nan |= lane_nan;
                                uint32_t value = lane_nan ? 0x7fbfffff :
                                    negate ? x ^ 0x80000000 : x & 0x7fffffff;
                                expected |= (uint64_t)value << (32 * lane);
                            }
                            uint32_t csr = 0x1004 | (enabled ? 0x800 : 0);
                            const uint32_t initial = csr;
                            OK(uc_reg_write(uc, UC_MIPS_REG_FCSR, &csr));
                            OK(uc_reg_write(uc, UC_MIPS_REG_F4, &input));
                            OK(uc_reg_write(uc, UC_MIPS_REG_F2, &sentinel));
                            bool trap = nan && enabled;
                            bool unsupported = !wide; // 74Kf does not implement PS.
                            TEST_CHECK(uc_emu_start(uc, pc, pc + 4, 0, 1) ==
                                ((trap || unsupported) ? UC_ERR_EXCEPTION : UC_ERR_OK));
                            uint64_t result = 0;
                            OK(uc_reg_read(uc, UC_MIPS_REG_FCSR, &csr));
                            OK(uc_reg_read(uc, UC_MIPS_REG_F2, &result));
                            uint32_t expected_csr = (initial & ~0x3f000u) |
                                (nan ? 0x10000u | (trap ? 0 : 0x40u) : 0);
                            TEST_CHECK(csr == (unsupported ? initial : expected_csr));
                            TEST_CHECK(result == ((trap || unsupported) ? sentinel : expected));
                        }
            }
            OK(uc_close(uc));
        }
}

static void on_reserved(uc_engine *uc, uint32_t number, void *user_data)
{
    *(uint32_t *)user_data = number;
    OK(uc_emu_stop(uc));
}

/* RECIP1.fmt and RSQRT1.fmt of microMIPS, with $f2 and $f4. Release 6 has
 * neither. It took them for MINA and MAX with a register that does not exist,
 * and RECIP1.D of the older releases for RECIP1.S. */
static void test_micromips_reciprocal_steps(void)
{
    static const struct {
        uint32_t word;
        uint64_t input, result;
        bool full_register;
    } cases[] = {
        {0x5444177b, 0x40000000, 0x3f000000, false}, // recip1.s
        {0x5444377b, 0x4000000000000000ull, 0x3fe0000000000000ull,
         true}, // recip1.d
        {0x5444577b, 0x4080000040000000ull, 0x3e8000003f000000ull,
         true},                                      // recip1.ps
        {0x5444077b, 0x40800000, 0x3f000000, false}, // rsqrt1.s
        {0x5444277b, 0x4010000000000000ull, 0x3fe0000000000000ull,
         true}, // rsqrt1.d
        {0x5444477b, 0x4180000040800000ull, 0x3e8000003f000000ull,
         true}, // rsqrt1.ps
    };
    static const struct {
        int mode, cpu;
        bool reserved;
    } models[] = {
        {UC_MODE_MIPS32, UC_CPU_MIPS32_MICROMIPS32R2_GENERIC, false},
        {UC_MODE_MIPS64, UC_CPU_MIPS64_MICROMIPS64R2_GENERIC, false},
        {UC_MODE_MIPS32, UC_CPU_MIPS32_MIPS32R6_GENERIC, true},
        {UC_MODE_MIPS64, UC_CPU_MIPS64_MICROMIPS64R6_GENERIC, true},
    };

    for (unsigned m = 0; m < sizeof(models) / sizeof(models[0]); ++m) {
        for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            const uint64_t before = 0x123456789abcdef0ull;
            bool wide = models[m].mode & UC_MODE_MIPS64;
            uint64_t status, result = 0;
            uint32_t raised = 0;
            uint8_t code[4];
            uc_engine *uc;
            uc_hook hook;

            TEST_CASE_("model=%u word=%08x", m, cases[i].word);
            for (unsigned k = 0; k < 4; ++k) {
                code[k] = cases[i].word >> (8 * ((k & 2 ? 0 : 2) + (k & 1)));
            }
            OK(uc_open(UC_ARCH_MIPS, models[m].mode | UC_MODE_LITTLE_ENDIAN,
                       &uc));
            OK(uc_ctl_set_cpu_model(uc, models[m].cpu));
            OK(uc_mem_map(uc, 0x10000, 4096, UC_PROT_ALL));
            OK(uc_mem_write(uc, 0x10000, code, sizeof(code)));
            status = read_word(uc, UC_MIPS_REG_CP0_STATUS);
            status |= 0x24000000; // CU1 and FR=1
            write_word(uc, UC_MIPS_REG_CP0_STATUS, status, wide);
            OK(uc_reg_write(uc, UC_MIPS_REG_F2, &before));
            OK(uc_reg_write(uc, UC_MIPS_REG_F4, &cases[i].input));
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_reserved, &raised, 1,
                           0));
            OK(uc_emu_start(uc, 0x10001, 0x10004, 0, 1));
            OK(uc_reg_read(uc, UC_MIPS_REG_F2, &result));
            TEST_CHECK(raised == (models[m].reserved ? 20 : 0));
            TEST_MSG("exception %u", raised);
            if (models[m].reserved) {
                TEST_CHECK(result == before);
            } else if (cases[i].full_register) {
                TEST_CHECK(result == cases[i].result);
            } else {
                TEST_CHECK((uint32_t)result == cases[i].result);
            }
            TEST_MSG("f2 %" PRIx64, result);
            OK(uc_close(uc));
        }
    }
}

static void on_exception(uc_engine *uc, uint32_t intno, void *user_data)
{
    *(uint32_t *)user_data = intno;
    OK(uc_emu_stop(uc));
}

/* The paired-single compares and conditional moves use two condition codes,
 * from an even one. From an odd one the result is unpredictable. From the last
 * one they named a ninth, whose bit is past the end of FCSR: the compares
 * changed its rounding mode. They are reserved. */
static void test_paired_condition_codes(void)
{
    /* f2 with f4, and f2 to f6 */
    static const uint32_t words[] = {
        0x46c41032, /* c.eq.ps $f2, $f4 */
        0x46c41072, /* cabs.eq.ps $f2, $f4 */
        0x46c01191, /* movf.ps $f6, $f2 */
        0x46c11191, /* movt.ps $f6, $f2 */
    };
    const uint64_t f2 = 0x3f80000040000000ull, f4 = 0x3f80000040400000ull;
    const uint64_t f6 = 0x1111111122222222ull;

    for (unsigned op = 0; op < 4; op++) {
        for (unsigned cc = 0; cc < 8; cc++) {
            const uint32_t word = words[op] | cc << (op < 2 ? 8 : 18);
            const uint8_t code[4] = {word >> 24, word >> 16 & 0xff,
                                     word >> 8 & 0xff, word & 0xff};
            /* of the two codes the first is 0 and the second 1, or both are
             * the other way round for the compares */
            const uint32_t first = 1u << (cc ? 24 + cc : 23);
            const uint32_t second = 1u << (24 + (cc & 6) + 1);
            const uint32_t before = op < 2 ? first | 2 : second | 2;
            uint32_t csr = before, want = second | 2, raised = 0;
            uint64_t status = 0, result = f6, moved = f6;
            uc_engine *uc;
            uc_hook hook;

            OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_BIG_ENDIAN, &uc));
            OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS64_MIPS64R2_GENERIC));
            OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
            status |= 0x24000000;
            OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
            OK(uc_mem_map(uc, 0x10000, 4096, UC_PROT_ALL));
            OK(uc_mem_write(uc, 0x10000, code, 4));
            OK(uc_reg_write(uc, UC_MIPS_REG_FCSR, &csr));
            OK(uc_reg_write(uc, UC_MIPS_REG_F2, &f2));
            OK(uc_reg_write(uc, UC_MIPS_REG_F4, &f4));
            OK(uc_reg_write(uc, UC_MIPS_REG_F6, &f6));
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_exception, &raised, 1,
                           0));
            OK(uc_emu_start(uc, 0x10000, 0x10004, 0, 0));
            OK(uc_reg_read(uc, UC_MIPS_REG_FCSR, &csr));
            OK(uc_reg_read(uc, UC_MIPS_REG_F6, &result));
            if (cc & 1) {
                want = before;
            } else if (op == 2) {
                moved = (f6 & 0xffffffff00000000ull) | (uint32_t)f2;
            } else if (op == 3) {
                moved = (f2 & 0xffffffff00000000ull) | (uint32_t)f6;
            }
            TEST_CHECK(raised == (cc & 1 ? 20 : 0) && csr == want &&
                       result == moved);
            TEST_MSG("%08x with code %u: exception %u, FCSR %x, f6 %" PRIx64,
                     word, cc, raised, csr, result);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"MIPS scalar legacy and ABS2008 sign operations", test_scalar_sign},
             {"MIPS paired-single arithmetic sign operations", test_paired_sign},
             {"microMIPS reciprocal steps", test_micromips_reciprocal_steps},
             {"MIPS paired-single condition codes", test_paired_condition_codes},
             {NULL, NULL}};
