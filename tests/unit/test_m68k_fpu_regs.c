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

static void record_intno(uc_engine *uc, uint32_t intno, void *user_data)
{
    *(int *)user_data = (int)intno;
    OK(uc_emu_stop(uc));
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
       is 2^-16443, the denormal 0x0000:0000...8, as the m68k exponent
       field 0 has the scale 2^-16383 */
    r = fp_op(0x0422, 1, 0x0003, 0, 0, 0);
    TEST_CHECK(r.exponent == 0 && r.mantissa == 8);
    TEST_MSG("unnormal to denormal: %04x:%016llx", r.exponent,
             (unsigned long long)r.mantissa);
    /* fsincos.x %fp0, %fp1:%fp0 of 2^16332 as an unnormal */
    r = fp_op(0x0031, 0x0c400016bb3d3328ull, 0x7fcb, 0, 0, 0x40);
    TEST_CHECK((r.exponent & 0x7fff) < 0x3fff);
    TEST_MSG("fsincos: %04x:%016llx", r.exponent, (unsigned long long)r.mantissa);
}

/* Runs one FMOVEM of control registers with A0 at data + 0x10 and returns
 * the interrupt raised, or -1; mem gets the 16 bytes from data. */
static int fmovem_ctl(uint16_t op, uint16_t ext, const uint32_t *in,
                      uint32_t *regs, uint32_t *a0, uint32_t *mem)
{
    static const uint64_t data = 0x20000;
    uint16_t words[2] = {op, ext};
    uc_engine *uc = open_with(words, 2);
    uc_hook hook;
    uint32_t sr = 0, addr = (uint32_t)data + 0x10;
    uint8_t buf[0x20];
    int intno = -1;

    OK(uc_mem_map(uc, data, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    for (int i = 0; i < 8; i++) {
        uint32_t v = in[i];
        uint8_t be[4] = {v >> 24, v >> 16, v >> 8, v};
        memcpy(buf + 4 * i, be, 4);
    }
    OK(uc_mem_write(uc, data, buf, sizeof(buf)));
    OK(uc_reg_write(uc, UC_M68K_REG_SR, &sr));
    OK(uc_reg_write(uc, UC_M68K_REG_A0, &addr));
    OK(uc_reg_write(uc, UC_M68K_REG_FPCR, &regs[0]));
    OK(uc_reg_write(uc, UC_M68K_REG_FPSR, &regs[1]));
    OK(uc_reg_write(uc, UC_M68K_REG_FPIAR, &regs[2]));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, record_intno, &intno, 1, 0));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 1));
    OK(uc_reg_read(uc, UC_M68K_REG_FPCR, &regs[0]));
    OK(uc_reg_read(uc, UC_M68K_REG_FPSR, &regs[1]));
    OK(uc_reg_read(uc, UC_M68K_REG_FPIAR, &regs[2]));
    OK(uc_reg_read(uc, UC_M68K_REG_A0, a0));
    OK(uc_mem_read(uc, data, buf, sizeof(buf)));
    for (int i = 0; i < 8; i++) {
        mem[i] = (uint32_t)buf[4 * i] << 24 | buf[4 * i + 1] << 16 |
                 buf[4 * i + 2] << 8 | buf[4 * i + 3];
    }
    OK(uc_close(uc));
    return intno;
}

/* FMOVEM of FPCR, FPSR and FPIAR put them in memory in the reverse of the
 * order the manual gives, FPCR at the lowest address, and with -(An) a
 * single FPCR or FPIAR stored the other one. */
static void test_m68k_fmovem_control_order(void)
{
    const uint32_t in[8] = {0x10, 0x0f000008, 0x1234, 0x30, 0x20, 0x0a000000,
                            0x5678, 0x04000000};
    uint32_t regs[3], mem[8], a0;

    /* fmovem.l (%a0), %fpcr/%fpsr: A0 is at in[4] */
    regs[0] = regs[1] = regs[2] = 0;
    TEST_CHECK(fmovem_ctl(0xf210, 0x9800, in, regs, &a0, mem) == -1);
    TEST_CHECK(regs[0] == 0x20 && regs[1] == 0x0a000000);
    TEST_MSG("fpcr %x fpsr %x", regs[0], regs[1]);
    /* fmovem.l %fpcr/%fpsr/%fpiar, (%a0) */
    regs[0] = 0x10, regs[1] = 0x02000000, regs[2] = 0xabcd;
    TEST_CHECK(fmovem_ctl(0xf210, 0xbc00, in, regs, &a0, mem) == -1);
    TEST_CHECK(mem[4] == 0x10 && mem[5] == 0x02000000 && mem[6] == 0xabcd);
    TEST_MSG("%x %x %x", mem[4], mem[5], mem[6]);
    /* fmovem.l %fpcr/%fpsr/%fpiar, -(%a0) */
    TEST_CHECK(fmovem_ctl(0xf220, 0xbc00, in, regs, &a0, mem) == -1);
    TEST_CHECK(mem[1] == 0x10 && mem[2] == 0x02000000 && mem[3] == 0xabcd);
    TEST_CHECK(a0 == 0x20004);
    TEST_MSG("%x %x %x a0 %x", mem[1], mem[2], mem[3], a0);
    /* fmovem.l %fpiar, -(%a0) and fmovem.l %fpcr, -(%a0) */
    TEST_CHECK(fmovem_ctl(0xf220, 0xa400, in, regs, &a0, mem) == -1);
    TEST_CHECK(mem[3] == 0xabcd && a0 == 0x2000c);
    TEST_CHECK(fmovem_ctl(0xf220, 0xb000, in, regs, &a0, mem) == -1);
    TEST_CHECK(mem[3] == 0x10 && a0 == 0x2000c);
    /* fmovem.l (%a0)+, %fpcr/%fpiar */
    regs[0] = regs[1] = regs[2] = 0;
    TEST_CHECK(fmovem_ctl(0xf218, 0x9400, in, regs, &a0, mem) == -1);
    TEST_CHECK(regs[0] == 0x20 && regs[2] == 0x0a000000 && a0 == 0x20018);
    TEST_MSG("fpcr %x fpiar %x a0 %x", regs[0], regs[2], a0);
    /* invalid: a store through (%a0)+ or PC-relative, a load from -(%a0) */
    TEST_CHECK(fmovem_ctl(0xf218, 0xb000, in, regs, &a0, mem) == 11);
    TEST_CHECK(fmovem_ctl(0xf23a, 0xb000, in, regs, &a0, mem) == 11);
    TEST_CHECK(fmovem_ctl(0xf220, 0x9000, in, regs, &a0, mem) == 11);
}

/* FPSR's accrued exception byte stayed as written: no instruction set
 * INEX, DZ or the others. */
static void test_m68k_fpsr_accrued(void)
{
    static const uint16_t fdiv[] = {0xf200, 0x0420};     /* fdiv.x %fp1, %fp0 */
    static const uint16_t fadd_read[] = {0xf200, 0x0422, /* fadd.x %fp1, %fp0 */
                                         0xf200, 0xa800}; /* fmove.l %fpsr, %d0 */
    const uint64_t one = 0x8000000000000000ull;
    uint32_t fpsr, d0 = 0;
    uc_engine *uc;

    /* 1 / 3: inexact */
    uc = open_with(fdiv, 2);
    put_fp(uc, UC_M68K_REG_FP0, one, 0x3fff);
    put_fp(uc, UC_M68K_REG_FP1, 0xc000000000000000ull, 0x4000);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_FPSR, &fpsr));
    TEST_CHECK((fpsr & 0xf8) == 0x08);
    TEST_MSG("1/3: fpsr %08x", fpsr);
    OK(uc_close(uc));
    /* 1 / 0: division by zero */
    uc = open_with(fdiv, 2);
    put_fp(uc, UC_M68K_REG_FP0, one, 0x3fff);
    put_fp(uc, UC_M68K_REG_FP1, 0, 0);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_FPSR, &fpsr));
    TEST_CHECK((fpsr & 0xf8) == 0x10);
    TEST_MSG("1/0: fpsr %08x", fpsr);
    OK(uc_close(uc));
    /* an accrued IOP written through the API stays through an exact
       addition, and FMOVE reads it */
    uc = open_with(fadd_read, 4);
    fpsr = 0x80;
    OK(uc_reg_write(uc, UC_M68K_REG_FPSR, &fpsr));
    put_fp(uc, UC_M68K_REG_FP0, one, 0x3fff);
    put_fp(uc, UC_M68K_REG_FP1, one, 0x3fff);
    OK(uc_emu_start(uc, code_start, code_start + 8, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_D0, &d0));
    TEST_CHECK((d0 & 0xf8) == 0x80);
    TEST_MSG("d0 %08x", d0);
    OK(uc_close(uc));
}

/* FETOXM1 was an illegal instruction, and the quotient byte of FMOD came
 * from the remainder instead of the quotient. */
static void test_m68k_fetoxm1_fmod(void)
{
    static const uint16_t fmod_d1[] = {0xf200, 0x0421,  /* fmod.x %fp1, %fp0 */
                                       0xf201, 0xa800}; /* fmove.l %fpsr, %d1 */
    const uint64_t one = 0x8000000000000000ull;
    uint32_t d1 = 0;
    uc_engine *uc;
    fp80 r;

    /* fetoxm1.x %fp0: e - 1 = 0x3fff:dbf0a8b1... */
    r = fp_op(0x0008, one, 0x3fff, 0, 0, 0);
    TEST_CHECK(r.exponent == 0x3fff && (r.mantissa >> 32) == 0xdbf0a8b1u);
    TEST_MSG("fetoxm1(1): %04x:%016llx", r.exponent,
             (unsigned long long)r.mantissa);
    /* 7 mod 2 and -7 mod 2: quotient 3, with the sign of the quotient */
    for (int neg = 0; neg < 2; neg++) {
        uc = open_with(fmod_d1, 4);
        put_fp(uc, UC_M68K_REG_FP0, 0xe000000000000000ull,
               (uint16_t)(0x4001 | (neg << 15)));
        put_fp(uc, UC_M68K_REG_FP1, one, 0x4000);
        OK(uc_emu_start(uc, code_start, code_start + 8, 0, 0));
        OK(uc_reg_read(uc, UC_M68K_REG_D1, &d1));
        TEST_CHECK(((d1 >> 16) & 0xff) == (neg ? 0x83u : 0x03u));
        TEST_MSG("fmod: fpsr %08x", d1);
        r = get_fp(uc, UC_M68K_REG_FP0);
        TEST_CHECK(r.exponent == (neg ? 0xbfff : 0x3fff) && r.mantissa == one);
        OK(uc_close(uc));
    }
}

/* Runs fmove.<fmt> %fp0, %d0 and returns D0, with the FPSR after it. */
static uint32_t fmove_to_d0(uint16_t ext, uint64_t m, uint16_t e,
                            uint32_t *fpsr)
{
    uint16_t words[2] = {0xf200, ext};
    uc_engine *uc = open_with(words, 2);
    uint32_t d0 = 0;

    put_fp(uc, UC_M68K_REG_FP0, m, e);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_D0, &d0));
    OK(uc_reg_read(uc, UC_M68K_REG_FPSR, fpsr));
    OK(uc_close(uc));
    return d0;
}

/*
 * Rounding to the precision took an infinity or a NaN for an overflow: FNEG
 * of a NaN gave an infinity, and FDMOVE of an infinity toward zero the
 * largest double, with OVFL. +inf converted to 0 instead of saturating, a
 * pseudo-NaN lost its payload in a conversion, a pseudo-denormal plus zero
 * took the exponent 1, as Intel's format would, and FINT's result was not
 * rounded to the precision.
 */
static void test_m68k_fp_special_values(void)
{
    uint32_t fpsr = 0;
    uint32_t d0;
    fp80 r;

    /* fneg.x %fp0 of a quiet NaN */
    r = fp_op(0x001a, 0xc000000000000001ull, 0x7fff, 0, 0, 0);
    TEST_CHECK(r.exponent == 0xffff && r.mantissa == 0xc000000000000001ull);
    TEST_MSG("fneg nan: %04x:%016llx", r.exponent,
             (unsigned long long)r.mantissa);
    /* fdmove.x %fp0 of -inf, toward zero */
    {
        uint16_t words[2] = {0xf200, 0x0044};
        uc_engine *uc = open_with(words, 2);
        uint32_t rz = 0x10;

        put_fp(uc, UC_M68K_REG_FP0, 0, 0xffff);
        OK(uc_reg_write(uc, UC_M68K_REG_FPCR, &rz));
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        r = get_fp(uc, UC_M68K_REG_FP0);
        OK(uc_reg_read(uc, UC_M68K_REG_FPSR, &fpsr));
        TEST_CHECK(r.exponent == 0xffff && r.mantissa == 0);
        TEST_CHECK((fpsr & 0xf8) == 0);
        TEST_MSG("fdmove -inf: %04x:%016llx fpsr %08x", r.exponent,
                 (unsigned long long)r.mantissa, fpsr);
        OK(uc_close(uc));
    }
    /* fmove.l %fp0, %d0 of +inf saturates, with IOP */
    d0 = fmove_to_d0(0x6000, 0, 0x7fff, &fpsr);
    TEST_CHECK(d0 == 0x7fffffff && (fpsr & 0x80));
    TEST_MSG("fmove.l inf: %08x fpsr %08x", d0, fpsr);
    /* fmove.s %fp0, %d0 of a pseudo-NaN keeps its payload */
    d0 = fmove_to_d0(0x6400, 0x4281885265332660ull, 0x7fff, &fpsr);
    TEST_CHECK(d0 == 0x7fc28188);
    TEST_MSG("fmove.s pseudo-nan: %08x", d0);
    /* fadd.x %fp1, %fp0: a pseudo-denormal plus zero */
    r = fp_op(0x0422, 0x8000000000000000ull, 0x0000, 0, 0, 0);
    TEST_CHECK(r.exponent == 0 && r.mantissa == 0x8000000000000000ull);
    TEST_MSG("pseudo-denormal + 0: %04x:%016llx", r.exponent,
             (unsigned long long)r.mantissa);
    /* fint.x %fp0 of 2^63 + 1 in single precision */
    r = fp_op(0x0001, 0x8000000000000001ull, 0x403e, 0, 0, 0x40);
    TEST_CHECK(r.exponent == 0x403e && r.mantissa == 0x8000000000000000ull);
    TEST_MSG("fint single: %04x:%016llx", r.exponent,
             (unsigned long long)r.mantissa);
    /* fsin.x %fp0 of a quiet NaN whose integer bit is clear: as it is */
    r = fp_op(0x000e, 0x4000000000000001ull, 0x7fff, 0, 0, 0);
    TEST_CHECK(r.exponent == 0x7fff && r.mantissa == 0x4000000000000001ull);
    TEST_MSG("fsin nan: %04x:%016llx", r.exponent,
             (unsigned long long)r.mantissa);
}

/* The quotient byte of FMOD for exponent differences of 64 and more: the
 * expected bytes are the exact quotients' signs and low 7 bits. */
static void test_m68k_fmod_large_quotient(void)
{
    static const uint16_t fmod_d1[] = {0xf200, 0x0421,  /* fmod.x %fp1, %fp0 */
                                       0xf201, 0xa800}; /* fmove.l %fpsr, %d1 */
    static const struct {
        uint16_t e0;
        uint64_t m0;
        uint16_t e1;
        uint64_t m1;
        uint32_t byte;
    } cases[] = {
        {0xb9ce, 0xf230c62b63c8c978ull, 0x3207, 0x83056a010a71eb94ull, 0xac},
        {0x7ffd, 0xdcea091bdb3ec8adull, 0xd7b4, 0xdb692201ca53ecccull, 0xeb},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_with(fmod_d1, 4);
        uint32_t d1 = 0;

        put_fp(uc, UC_M68K_REG_FP0, cases[i].m0, cases[i].e0);
        put_fp(uc, UC_M68K_REG_FP1, cases[i].m1, cases[i].e1);
        OK(uc_emu_start(uc, code_start, code_start + 8, 0, 0));
        OK(uc_reg_read(uc, UC_M68K_REG_D1, &d1));
        TEST_CHECK(((d1 >> 16) & 0xff) == cases[i].byte);
        TEST_MSG("case %u: fpsr %08x", (unsigned)i, d1);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_m68k_fp_data_registers", test_m68k_fp_data_registers},
             {"test_m68k_fmod_large_quotient", test_m68k_fmod_large_quotient},
             {"test_m68k_fp_special_values", test_m68k_fp_special_values},
             {"test_m68k_fetoxm1_fmod", test_m68k_fetoxm1_fmod},
             {"test_m68k_fpsr_accrued", test_m68k_fpsr_accrued},
             {"test_m68k_fmovem_control_order", test_m68k_fmovem_control_order},
             {"test_m68k_fp_encodings", test_m68k_fp_encodings},
             {"test_m68k_fpcr", test_m68k_fpcr},
             {"test_m68k_fpsr", test_m68k_fpsr},
             {"test_m68k_fpiar", test_m68k_fpiar},
             {"test_m68k_fp_context", test_m68k_fp_context},
             {NULL, NULL}};
