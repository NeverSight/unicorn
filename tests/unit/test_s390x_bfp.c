/* Original s390x binary floating point regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;

static uc_engine *open_with(const uint8_t *code, size_t len)
{
    uc_engine *uc;
    uint64_t cr0 = 0x60000; /* AFP registers and vectors enabled */

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    OK(uc_reg_write(uc, UC_S390X_REG_CR0, &cr0));
    return uc;
}

static void set_f(uc_engine *uc, int r, uint64_t v)
{
    OK(uc_reg_write(uc, UC_S390X_REG_F0 + r, &v));
}

static uint64_t get_f(uc_engine *uc, int r)
{
    uint64_t v = 0;
    OK(uc_reg_read(uc, UC_S390X_REG_F0 + r, &v));
    return v;
}

static uint32_t cc_of(uc_engine *uc)
{
    uint64_t pswm = 0;
    OK(uc_reg_read(uc, UC_S390X_REG_PSWM, &pswm));
    return (pswm >> 44) & 3;
}

/* A FPC written through the register API sets the rounding mode, as SET
 * FPC does; before, the mode stayed round to nearest. */
static void test_s390x_fpc_rounding_mode(void)
{
    /* cfdbr %r1, 0, %f0: the current rounding mode */
    static const uint8_t code[] = {0xb3, 0x99, 0x00, 0x10};
    uc_engine *uc = open_with(code, sizeof(code));
    uint32_t fpc = 1, bad = 4; /* round toward zero; 4 is no mode */
    uint64_t r1 = 0;

    set_f(uc, 0, 0x3ffe666666666666ULL); /* 1.9 */
    OK(uc_reg_write(uc, UC_S390X_REG_FPC, &fpc));
    uc_assert_err(UC_ERR_ARG, uc_reg_write(uc, UC_S390X_REG_FPC, &bad));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_R1, &r1));
    TEST_CHECK((uint32_t)r1 == 1);
    TEST_MSG("r1 0x%llx", (unsigned long long)r1);
    OK(uc_close(uc));
}

/* A conversion to an integer sets CC 3 for a NaN or an out-of-range
 * value, gives INT32_MIN (unsigned: 0) for a NaN, and reports inexact with
 * an invalid operation that is not a NaN. */
static void test_s390x_convert_to_fixed(void)
{
    static const uint8_t cfdbr[] = {0xb3, 0x99, 0x00, 0x10};
    static const uint8_t clfdbr[] = {0xb3, 0x9d, 0x00, 0x10};
    static const struct {
        const uint8_t *code;
        uint64_t f0;
        uint32_t r1, flags;
    } cases[] = {
        {cfdbr, 0x4415af1d78b58c40ULL, 0x7fffffff, 0x88}, /* 1e20 */
        {cfdbr, 0x7ff8000000000000ULL, 0x80000000, 0x80}, /* NaN */
        {clfdbr, 0x7ff8000000000000ULL, 0x00000000, 0x80},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_with(cases[i].code, 4);
        uint64_t r1 = 0;
        uint32_t fpc = 0;

        set_f(uc, 0, cases[i].f0);
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        OK(uc_reg_read(uc, UC_S390X_REG_R1, &r1));
        OK(uc_reg_read(uc, UC_S390X_REG_FPC, &fpc));
        TEST_CHECK((uint32_t)r1 == cases[i].r1 && cc_of(uc) == 3 &&
                   ((fpc >> 16) & 0xff) == cases[i].flags);
        TEST_MSG("%zu: r1 0x%x cc %u fpc 0x%x", i, (uint32_t)r1, cc_of(uc),
                 fpc);
        OK(uc_close(uc));
    }
}

/* MDEBR multiplies two short operands, MXDBR two long ones; SQXBR wrote
 * its result pair from a single temporary and crashed the translator. */
static void test_s390x_multiply_wider(void)
{
    static const uint8_t mdebr[] = {0xb3, 0x0c, 0x00, 0x12};
    static const uint8_t mxdbr[] = {0xb3, 0x07, 0x00, 0x12};
    static const uint8_t sqxbr[] = {0xb3, 0x16, 0x00, 0x04};
    uc_engine *uc;

    uc = open_with(mdebr, sizeof(mdebr));
    set_f(uc, 1, 0x4000000000000000ULL); /* 2.0f */
    set_f(uc, 2, 0x4040000000000000ULL); /* 3.0f */
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK(get_f(uc, 1) == 0x4018000000000000ULL);
    TEST_MSG("mdebr 0x%llx", (unsigned long long)get_f(uc, 1));
    OK(uc_close(uc));

    uc = open_with(mxdbr, sizeof(mxdbr));
    set_f(uc, 1, 0x4000000000000000ULL); /* 2.0 */
    set_f(uc, 3, 0x123456789abcdef0ULL);
    set_f(uc, 2, 0x4008000000000000ULL); /* 3.0 */
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK(get_f(uc, 1) == 0x4001800000000000ULL && get_f(uc, 3) == 0);
    TEST_MSG("mxdbr 0x%llx 0x%llx", (unsigned long long)get_f(uc, 1),
             (unsigned long long)get_f(uc, 3));
    OK(uc_close(uc));

    uc = open_with(sqxbr, sizeof(sqxbr));
    set_f(uc, 4, 0x4001000000000000ULL); /* 4.0 */
    set_f(uc, 6, 0);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK(get_f(uc, 0) == 0x4000000000000000ULL && get_f(uc, 2) == 0);
    OK(uc_close(uc));
}

/* NaN results: a signaling NaN before a quiet one, the first operand
 * before the second, the third operand first in a multiply and add, and a
 * signaling NaN quieted when it widens to extended. */
static void test_s390x_nan_results(void)
{
    static const uint8_t aebr[] = {0xb3, 0x0a, 0x00, 0x02};
    static const uint8_t maebr[] = {0xb3, 0x0e, 0x10, 0x32};
    static const uint8_t lxdbr[] = {0xb3, 0x05, 0x00, 0x02};
    uc_engine *uc;

    uc = open_with(aebr, sizeof(aebr));
    set_f(uc, 0, 0x7fc1000000000000ULL);
    set_f(uc, 2, 0x7fa2000000000000ULL);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK(get_f(uc, 0) >> 32 == 0x7fe20000);
    TEST_MSG("aebr snan 0x%llx", (unsigned long long)get_f(uc, 0));
    OK(uc_close(uc));

    uc = open_with(aebr, sizeof(aebr));
    set_f(uc, 0, 0x7fc1000000000000ULL);
    set_f(uc, 2, 0x7fc2000000000000ULL);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK(get_f(uc, 0) >> 32 == 0x7fc10000);
    TEST_MSG("aebr qnan 0x%llx", (unsigned long long)get_f(uc, 0));
    OK(uc_close(uc));

    uc = open_with(maebr, sizeof(maebr));
    set_f(uc, 1, 0x3f80000000000000ULL);
    set_f(uc, 2, 0x7fc2000000000000ULL);
    set_f(uc, 3, 0x7fc3000000000000ULL);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK(get_f(uc, 1) >> 32 == 0x7fc30000);
    TEST_MSG("maebr 0x%llx", (unsigned long long)get_f(uc, 1));
    OK(uc_close(uc));

    uc = open_with(lxdbr, sizeof(lxdbr));
    set_f(uc, 2, 0x7ff4000000000000ULL);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK(get_f(uc, 0) == 0x7fffc00000000000ULL);
    TEST_MSG("lxdbr 0x%llx", (unsigned long long)get_f(uc, 0));
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_fpc_rounding_mode", test_s390x_fpc_rounding_mode},
             {"test_s390x_convert_to_fixed", test_s390x_convert_to_fixed},
             {"test_s390x_multiply_wider", test_s390x_multiply_wider},
             {"test_s390x_nan_results", test_s390x_nan_results},
             {NULL, NULL}};
