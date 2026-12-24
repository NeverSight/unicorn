/* Original m68k FPU register API tests, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;

/* An 80-bit register value: the mantissa, then the sign and exponent */
typedef struct fp80 {
    uint64_t mantissa;
    uint16_t exponent;
} fp80;

static void put_fp(uc_engine *uc, int reg, uint64_t mantissa, uint16_t exp)
{
    uint8_t buf[10];

    memcpy(buf, &mantissa, 8);
    memcpy(buf + 8, &exp, 2);
    OK(uc_reg_write(uc, reg, buf));
}

static fp80 get_fp(uc_engine *uc, int reg)
{
    uint8_t buf[10];
    fp80 v;

    OK(uc_reg_read(uc, reg, buf));
    memcpy(&v.mantissa, buf, 8);
    memcpy(&v.exponent, buf + 8, 2);
    return v;
}

static uc_engine *open_with(const uint16_t *words, size_t n)
{
    uc_engine *uc;
    uint8_t code[16];

    for (size_t i = 0; i < n; i++) {
        code[2 * i] = words[i] >> 8;
        code[2 * i + 1] = words[i] & 0xff;
    }
    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68040));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, 2 * n));
    return uc;
}

/* The m68k engine had no FPU registers: a program's FPU state could be
 * neither set nor read. */
static void test_m68k_fp_data_registers(void)
{
    static const uint16_t fadd[] = {0xf200, 0x0422}; /* fadd.x %fp1, %fp0 */
    uc_engine *uc = open_with(fadd, 2);
    fp80 r;
    size_t size = 4;
    uint8_t small[4];

    put_fp(uc, UC_M68K_REG_FP0, 0xc000000000000000ull, 0x3fff); /* 1.5 */
    put_fp(uc, UC_M68K_REG_FP1, 0x9000000000000000ull, 0x4000); /* 2.25 */
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    r = get_fp(uc, UC_M68K_REG_FP0);
    TEST_CHECK(r.mantissa == 0xf000000000000000ull && r.exponent == 0x4000);
    TEST_MSG("fp0 %016llx %04x", (unsigned long long)r.mantissa, r.exponent);
    r = get_fp(uc, UC_M68K_REG_FP1);
    TEST_CHECK(r.mantissa == 0x9000000000000000ull && r.exponent == 0x4000);
    /* a buffer too small for the value */
    TEST_CHECK(uc_reg_read2(uc, UC_M68K_REG_FP0, small, &size) ==
               UC_ERR_OVERFLOW);
    OK(uc_close(uc));
}

/* FPCR selects the rounding: 1/3 rounds up to nearest and down toward
 * zero. */
static void test_m68k_fpcr(void)
{
    static const uint16_t fdiv[] = {0xf200, 0x0420}; /* fdiv.x %fp1, %fp0 */
    static const uint32_t modes[2] = {0x00, 0x10};   /* RN, RZ */
    static const uint64_t third[2] = {0xaaaaaaaaaaaaaaabull,
                                      0xaaaaaaaaaaaaaaaaull};

    for (int i = 0; i < 2; i++) {
        uc_engine *uc = open_with(fdiv, 2);
        uint32_t fpcr = 0;
        fp80 r;

        put_fp(uc, UC_M68K_REG_FP0, 0x8000000000000000ull, 0x3fff); /* 1 */
        put_fp(uc, UC_M68K_REG_FP1, 0xc000000000000000ull, 0x4000); /* 3 */
        OK(uc_reg_write(uc, UC_M68K_REG_FPCR, &modes[i]));
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        r = get_fp(uc, UC_M68K_REG_FP0);
        TEST_CHECK(r.mantissa == third[i] && r.exponent == 0x3ffd);
        TEST_MSG("mode %x: %016llx %04x", modes[i],
                 (unsigned long long)r.mantissa, r.exponent);
        OK(uc_reg_read(uc, UC_M68K_REG_FPCR, &fpcr));
        TEST_CHECK(fpcr == modes[i]);
        OK(uc_close(uc));
    }
}

/* FPSR: a condition written through the API is the one FScc tests, and
 * an FTST sets it. */
static void test_m68k_fpsr(void)
{
    static const uint16_t fseq[] = {0xf240, 0x0001};  /* fseq %d0 */
    static const uint16_t ftst[] = {0xf201, 0x403a};  /* ftst.l %d1 */
    uint32_t fpsr = 0x04000000, d0 = 0, d1 = 0;      /* Z */
    uc_engine *uc = open_with(fseq, 2);

    OK(uc_reg_write(uc, UC_M68K_REG_FPSR, &fpsr));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_D0, &d0));
    TEST_CHECK((d0 & 0xff) == 0xff);
    OK(uc_close(uc));

    uc = open_with(ftst, 2);
    OK(uc_reg_write(uc, UC_M68K_REG_D1, &d1));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_FPSR, &fpsr));
    TEST_CHECK((fpsr & 0x0f000000) == 0x04000000);
    TEST_MSG("fpsr %08x", fpsr);
    OK(uc_close(uc));
}

/* FPIAR read as 0 and dropped what FMOVE wrote to it. */
static void test_m68k_fpiar(void)
{
    static const uint16_t code[] = {
        0xf200, 0xa400, /* fmove.l %fpiar, %d0 */
        0xf201, 0x8400, /* fmove.l %d1, %fpiar */
    };
    uint32_t fpiar = 0x12345678, d0 = 0, d1 = 0x9abcdef0;
    uc_engine *uc = open_with(code, 4);

    OK(uc_reg_write(uc, UC_M68K_REG_FPIAR, &fpiar));
    OK(uc_reg_write(uc, UC_M68K_REG_D1, &d1));
    OK(uc_emu_start(uc, code_start, code_start + 8, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_D0, &d0));
    OK(uc_reg_read(uc, UC_M68K_REG_FPIAR, &fpiar));
    TEST_CHECK(d0 == 0x12345678 && fpiar == 0x9abcdef0);
    TEST_MSG("d0 %08x fpiar %08x", d0, fpiar);
    OK(uc_close(uc));
}

/* A context keeps the FPU registers. */
static void test_m68k_fp_context(void)
{
    static const uint16_t nop[] = {0x4e71};
    uc_engine *uc = open_with(nop, 1);
    uc_context *ctx;
    uint32_t fpcr = 0x10, fpiar = 0x55;
    fp80 r;

    put_fp(uc, UC_M68K_REG_FP3, 0x8000000000000000ull, 0x3fff);
    OK(uc_reg_write(uc, UC_M68K_REG_FPCR, &fpcr));
    OK(uc_reg_write(uc, UC_M68K_REG_FPIAR, &fpiar));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    put_fp(uc, UC_M68K_REG_FP3, 0, 0);
    fpcr = 0;
    fpiar = 0;
    OK(uc_reg_write(uc, UC_M68K_REG_FPCR, &fpcr));
    OK(uc_reg_write(uc, UC_M68K_REG_FPIAR, &fpiar));
    OK(uc_context_restore(uc, ctx));
    r = get_fp(uc, UC_M68K_REG_FP3);
    OK(uc_reg_read(uc, UC_M68K_REG_FPCR, &fpcr));
    OK(uc_reg_read(uc, UC_M68K_REG_FPIAR, &fpiar));
    TEST_CHECK(r.mantissa == 0x8000000000000000ull && r.exponent == 0x3fff);
    TEST_CHECK(fpcr == 0x10 && fpiar == 0x55);
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* Runs one FPU instruction on FP0 and FP1 and returns FP0. */
static fp80 fp_op(uint16_t cmd, uint64_t m0, uint16_t e0, uint64_t m1,
                  uint16_t e1, uint32_t fpcr)
{
    uint16_t words[2] = {0xf200, cmd};
    uc_engine *uc = open_with(words, 2);
    fp80 r;

    put_fp(uc, UC_M68K_REG_FP0, m0, e0);
    put_fp(uc, UC_M68K_REG_FP1, m1, e1);
    OK(uc_reg_write(uc, UC_M68K_REG_FPCR, &fpcr));
    /* the timeout bounds an instruction that would not end */
    OK(uc_emu_start(uc, code_start, code_start + 4, 5 * 1000 * 1000, 0));
    r = get_fp(uc, UC_M68K_REG_FP0);
    OK(uc_close(uc));
    return r;
}

/* The m68k infinity, which the FPU itself produces with the integer bit
 * clear, gave a NaN as an operand, and so did an unnormal: the arithmetic
 * took both for invalid encodings. FSINCOS of a huge unnormal never
 * returned. */
static void test_m68k_fp_encodings(void)
{
    const uint64_t one = 0x8000000000000000ull;
    fp80 r;

    /* fadd.x %fp1, %fp0: inf + 1 */
    r = fp_op(0x0422, 0, 0x7fff, one, 0x3fff, 0);
    TEST_CHECK(r.exponent == 0x7fff && r.mantissa == 0);
    TEST_MSG("inf + 1: %04x:%016llx", r.exponent, (unsigned long long)r.mantissa);
    /* fmul.x %fp1, %fp0: -inf * 1 */
    r = fp_op(0x0423, 0, 0xffff, one, 0x3fff, 0);
    TEST_CHECK(r.exponent == 0xffff && r.mantissa == 0);
    /* an unnormal 0.5, 0x3fff:4000..., plus 0.25 */
    r = fp_op(0x0422, 0x4000000000000000ull, 0x3fff, one, 0x3ffd, 0);
    TEST_CHECK(r.exponent == 0x3ffe && r.mantissa == 0xc000000000000000ull);
    TEST_MSG("unnormal 0.5 + 0.25: %04x:%016llx", r.exponent,
             (unsigned long long)r.mantissa);
    /* an unnormal too small to normalize is a denormal: 0x0003:0000...1
       is 2^-16446, the denormal 0x0000:0000...4 */
    r = fp_op(0x0422, 1, 0x0003, 0, 0, 0);
    TEST_CHECK(r.exponent == 0 && r.mantissa == 4);
    TEST_MSG("unnormal to denormal: %04x:%016llx", r.exponent,
             (unsigned long long)r.mantissa);
    /* fsincos.x %fp0, %fp1:%fp0 of 2^16332 as an unnormal */
    r = fp_op(0x0031, 0x0c400016bb3d3328ull, 0x7fcb, 0, 0, 0x40);
    TEST_CHECK((r.exponent & 0x7fff) < 0x3fff);
    TEST_MSG("fsincos: %04x:%016llx", r.exponent, (unsigned long long)r.mantissa);
}

TEST_LIST = {{"test_m68k_fp_data_registers", test_m68k_fp_data_registers},
             {"test_m68k_fp_encodings", test_m68k_fp_encodings},
             {"test_m68k_fpcr", test_m68k_fpcr},
             {"test_m68k_fpsr", test_m68k_fpsr},
             {"test_m68k_fpiar", test_m68k_fpiar},
             {"test_m68k_fp_context", test_m68k_fp_context},
             {NULL, NULL}};
