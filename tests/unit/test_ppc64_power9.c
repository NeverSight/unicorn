/* Original POWER9 regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Results, FPSCR status and decoding a differential run against upstream
 * QEMU found wrong on POWER9. Vector values are two uint64_t, the least
 * significant doubleword first. */

static const uint64_t code_start = 0x10000;
static const uint64_t data_start = 0x20000;

static int hook_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    OK(uc_emu_stop(uc));
}

static uc_engine *p9_open(uint32_t insn)
{
    uc_engine *uc;
    uc_hook hook;
    uint8_t code[4] = {insn >> 24, insn >> 16, insn >> 8, insn};
    uint64_t msr = 0;

    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_PPC64_POWER9_V2_0));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, 4));
    OK(uc_reg_read(uc, UC_PPC_REG_MSR, &msr));
    msr |= (1ULL << 63) | (1u << 25) | (1u << 23) | (1u << 13);
    OK(uc_reg_write(uc, UC_PPC_REG_MSR, &msr));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    return uc;
}

static void p9_run(uc_engine *uc)
{
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
}

static void set_vs(uc_engine *uc, int n, uint64_t hi, uint64_t lo)
{
    uint64_t v[2] = {lo, hi};
    OK(uc_reg_write(uc, n < 32 ? UC_PPC_REG_VS0 + n : UC_PPC_REG_V0 + n - 32,
                    v));
}

static void get_vs(uc_engine *uc, int n, uint64_t *hi, uint64_t *lo)
{
    uint64_t v[2];
    OK(uc_reg_read(uc, n < 32 ? UC_PPC_REG_VS0 + n : UC_PPC_REG_V0 + n - 32,
                   v));
    *lo = v[0];
    *hi = v[1];
}

/* lfd 4, 0(5) and xsadddp 4, 5, 6 clear doubleword 1 of VS4. */
static void test_p9_scalar_results_clear_dw1(void)
{
    uc_engine *uc = p9_open(0xc8850000);
    uint64_t r5 = data_start, hi, lo;

    OK(uc_mem_write(uc, data_start, "\x3f\xf0\x00\x00\x00\x00\x00\x00", 8));
    OK(uc_reg_write(uc, UC_PPC_REG_5, &r5));
    set_vs(uc, 4, 0x1111, 0x2222);
    p9_run(uc);
    get_vs(uc, 4, &hi, &lo);
    TEST_CHECK(hi == 0x3ff0000000000000ULL && lo == 0);
    TEST_MSG("lfd: vs4 %016" PRIx64 " %016" PRIx64, hi, lo);
    OK(uc_close(uc));

    uc = p9_open(0xf0853100);
    set_vs(uc, 4, 0x1111, 0x2222);
    set_vs(uc, 5, 0x3ff0000000000000ULL, 0x5555);
    set_vs(uc, 6, 0x4000000000000000ULL, 0x6666);
    p9_run(uc);
    get_vs(uc, 4, &hi, &lo);
    TEST_CHECK(hi == 0x4008000000000000ULL && lo == 0);
    TEST_MSG("xsadddp: vs4 %016" PRIx64 " %016" PRIx64, hi, lo);
    OK(uc_close(uc));
}

/* xvaddsp 4, 5, 6 with an inexact sum sets XX but leaves FI alone. */
static void test_p9_vector_leaves_fi(void)
{
    uc_engine *uc = p9_open(0xf0853200);
    uint32_t fpscr = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_FPSCR, &fpscr));
    set_vs(uc, 5, 0x3f8000003f800000ULL, 0x3f8000003f800000ULL);
    set_vs(uc, 6, 0x3080000030800000ULL, 0x3080000030800000ULL);
    p9_run(uc);
    OK(uc_reg_read(uc, UC_PPC_REG_FPSCR, &fpscr));
    TEST_CHECK((fpscr & 0x02000000) != 0 && (fpscr & 0x00020000) == 0);
    TEST_MSG("fpscr 0x%08x", fpscr);
    OK(uc_close(uc));
}

/* xvcvdpsp 4, 5 writes each single to both words of its doubleword. */
static void test_p9_xvcvdpsp_pairs(void)
{
    uc_engine *uc = p9_open(0xf0802e24);
    uint64_t hi, lo;

    set_vs(uc, 5, 0x3ff0000000000000ULL, 0x4000000000000000ULL);
    p9_run(uc);
    get_vs(uc, 4, &hi, &lo);
    TEST_CHECK(hi == 0x3f8000003f800000ULL && lo == 0x4000000040000000ULL);
    TEST_MSG("vs4 %016" PRIx64 " %016" PRIx64, hi, lo);
    OK(uc_close(uc));
}

/* xscvdpsxds 4, 5 saturates 1e30; only a NaN gives 0x8000000000000000. */
static void test_p9_xscvdpsxds_saturates(void)
{
    static const uint64_t in[2] = {0x46293e5939a08ceaULL,
                                   0x7ff8000000000000ULL};
    static const uint64_t out[2] = {0x7fffffffffffffffULL,
                                    0x8000000000000000ULL};

    for (int i = 0; i < 2; i++) {
        uc_engine *uc = p9_open(0xf0802d60);
        uint64_t hi, lo;

        set_vs(uc, 5, in[i], 0);
        p9_run(uc);
        get_vs(uc, 4, &hi, &lo);
        TEST_CHECK(hi == out[i]);
        TEST_MSG("in %016" PRIx64 ": %016" PRIx64, in[i], hi);
        OK(uc_close(uc));
    }
}

/* xsmaxcdp 33, 34, 35 names VSX registers 33-35 (V1-V3). */
static void test_p9_xsmaxcdp_registers(void)
{
    uc_engine *uc = p9_open(0xf0221c07);
    uint64_t hi, lo, f1;

    set_vs(uc, 1, 0x1234, 0x5678);
    set_vs(uc, 34, 0x3ff0000000000000ULL, 0);
    set_vs(uc, 35, 0x4000000000000000ULL, 0);
    p9_run(uc);
    get_vs(uc, 33, &hi, &lo);
    OK(uc_reg_read(uc, UC_PPC_REG_FPR1, &f1));
    TEST_CHECK(hi == 0x4000000000000000ULL && lo == 0);
    TEST_CHECK(f1 == 0x1234);
    TEST_MSG("vs33 %016" PRIx64 " %016" PRIx64 ", f1 %016" PRIx64, hi, lo,
             f1);
    OK(uc_close(uc));
}

/* xscmpudp 1, 5, 6 with a NaN is unordered alone, in CR1 and FPCC. */
static void test_p9_xscmpudp_unordered(void)
{
    uc_engine *uc = p9_open(0xf0853118);
    uint32_t cr = 0, fpscr = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_CR, &cr));
    set_vs(uc, 5, 0x7ff8000000000000ULL, 0);
    set_vs(uc, 6, 0x3ff0000000000000ULL, 0);
    p9_run(uc);
    OK(uc_reg_read(uc, UC_PPC_REG_CR, &cr));
    OK(uc_reg_read(uc, UC_PPC_REG_FPSCR, &fpscr));
    TEST_CHECK(((cr >> 24) & 0xf) == 0x1);
    TEST_CHECK((fpscr & 0xf000) == 0x1000);
    TEST_MSG("cr 0x%08x fpscr 0x%08x", cr, fpscr);
    OK(uc_close(uc));
}

/* mffsl 4 returns NI with RN. */
static void test_p9_mffsl_ni(void)
{
    uc_engine *uc = p9_open(0xfc98048e);
    uint32_t fpscr = 0x5;
    uint64_t f4 = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_FPSCR, &fpscr));
    p9_run(uc);
    OK(uc_reg_read(uc, UC_PPC_REG_FPR4, &f4));
    TEST_CHECK((f4 & 0xff) == 0x5);
    TEST_MSG("f4 %016" PRIx64, f4);
    OK(uc_close(uc));
}

/* divde 3, 4, 5 of 1 by 5 is 2^64 / 5; divdeo of 3 by 5 overflows and
 * sets OV and OV32. */
static void test_p9_divde(void)
{
    uc_engine *uc = p9_open(0x7c642b52);
    uint64_t r4 = 1, r5 = 5, r3 = 0;
    uint32_t xer = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_4, &r4));
    OK(uc_reg_write(uc, UC_PPC_REG_5, &r5));
    p9_run(uc);
    OK(uc_reg_read(uc, UC_PPC_REG_3, &r3));
    TEST_CHECK(r3 == 0x3333333333333333ULL);
    TEST_MSG("divde: r3 %016" PRIx64, r3);
    OK(uc_close(uc));

    uc = p9_open(0x7c642f52);
    r4 = 3;
    OK(uc_reg_write(uc, UC_PPC_REG_XER, &xer));
    OK(uc_reg_write(uc, UC_PPC_REG_4, &r4));
    OK(uc_reg_write(uc, UC_PPC_REG_5, &r5));
    p9_run(uc);
    OK(uc_reg_read(uc, UC_PPC_REG_XER, &xer));
    TEST_CHECK((xer & 0xc0080000) == 0xc0080000);
    TEST_MSG("divdeo: xer 0x%08x", xer);
    OK(uc_close(uc));
}

typedef struct {
    const char *name;
    uint32_t insn;
    int raises;
} Form;

static const Form forms[] = {
    {"ld", 0xe8650000, 0},
    {"ld with DS extended opcode 3", 0xe8650003, 1},
    {"maddld", 0x106429b3, 0},
    {"maddld with bit 31 clear", 0x106429b2, 1},
    {"xvabsdp", 0xf0802f64, 0},
    {"xvabsdp with a nonzero field 11-15", 0xf0832f64, 1},
    {"isel with bit 31", 0x7c64289e | 1, 0},
    {"dquaq with FRTp 16", 0xfe12a006, 0},
    {"dquaq with an odd FRTp", 0xfe32a006, 1},
};

static void test_p9_decode(void)
{
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++) {
        uc_engine *uc = p9_open(forms[i].insn);
        uint64_t r5 = data_start;

        OK(uc_reg_write(uc, UC_PPC_REG_5, &r5));
        p9_run(uc);
        TEST_CHECK(hook_count == forms[i].raises);
        TEST_MSG("%s (0x%08x): %d interrupts", forms[i].name, forms[i].insn,
                 hook_count);
        OK(uc_close(uc));
    }
}

/* addex 3, 4, 5, 0 has no record form: bit 31 leaves CR0 alone. */
static void test_p9_addex_no_record(void)
{
    uc_engine *uc = p9_open(0x7c642954 | 1);
    uint32_t cr = 0x12345678;

    OK(uc_reg_write(uc, UC_PPC_REG_CR, &cr));
    p9_run(uc);
    OK(uc_reg_read(uc, UC_PPC_REG_CR, &cr));
    TEST_CHECK(hook_count == 0 && cr == 0x12345678);
    TEST_MSG("cr 0x%08x", cr);
    OK(uc_close(uc));
}

/* vmsumudm 3, 4, 5, 6: 2^63 * 4 + 3 * 7 + 1, as a 128-bit sum. */
static void test_p9_vmsumudm(void)
{
    uc_engine *uc = p9_open(0x106429a3);
    uint64_t hi, lo;

    set_vs(uc, 36, 0x8000000000000000ULL, 3);
    set_vs(uc, 37, 4, 7);
    set_vs(uc, 38, 0, 1);
    p9_run(uc);
    get_vs(uc, 35, &hi, &lo);
    TEST_CHECK(hook_count == 0 && hi == 2 && lo == 22);
    TEST_MSG("v3 %016" PRIx64 " %016" PRIx64, hi, lo);
    OK(uc_close(uc));
}

/* addg6s 3, 4, 5 of 9 and 9: the low nibble carries, the others give 6. */
static void test_p9_addg6s(void)
{
    uc_engine *uc = p9_open(0x7c642894);
    uint64_t r4 = 9, r5 = 9, r3 = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_4, &r4));
    OK(uc_reg_write(uc, UC_PPC_REG_5, &r5));
    p9_run(uc);
    OK(uc_reg_read(uc, UC_PPC_REG_3, &r3));
    TEST_CHECK(hook_count == 0 && r3 == 0x6666666666666660ULL);
    TEST_MSG("r3 %016" PRIx64, r3);
    OK(uc_close(uc));
}

/* cbcdtd 3, 4 then cdtbcd 5, 3 bring six BCD digits per word back. */
static void test_p9_bcd_assist(void)
{
    uc_engine *uc;
    uc_hook hook;
    uint8_t code[8] = {0x7c, 0x83, 0x02, 0x74, 0x7c, 0x65, 0x02, 0x34};
    uint64_t r4 = 0x0098765400123456ULL, r3 = 0, r5 = 0, msr = 0;

    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_PPC64_POWER9_V2_0));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, 8));
    OK(uc_reg_read(uc, UC_PPC_REG_MSR, &msr));
    msr |= 1ULL << 63;
    OK(uc_reg_write(uc, UC_PPC_REG_MSR, &msr));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    OK(uc_reg_write(uc, UC_PPC_REG_4, &r4));
    OK(uc_emu_start(uc, code_start, code_start + 8, 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_3, &r3));
    OK(uc_reg_read(uc, UC_PPC_REG_5, &r5));
    TEST_CHECK(hook_count == 0 && r5 == r4 && r3 != r4);
    TEST_MSG("dpd %016" PRIx64 " bcd %016" PRIx64, r3, r5);
    OK(uc_close(uc));
}

/* lxvwsx 34, 0, 5 splats the word to all four words of VS34. */
static void test_p9_lxvwsx(void)
{
    uc_engine *uc = p9_open(0x7c402ad9);
    uint64_t r5 = data_start, hi, lo;

    OK(uc_mem_write(uc, data_start, "\xde\xad\xbe\xef", 4));
    OK(uc_reg_write(uc, UC_PPC_REG_5, &r5));
    p9_run(uc);
    get_vs(uc, 34, &hi, &lo);
    TEST_CHECK(hook_count == 0 && hi == 0xdeadbeefdeadbeefULL &&
               lo == 0xdeadbeefdeadbeefULL);
    TEST_MSG("vs34 %016" PRIx64 " %016" PRIx64, hi, lo);
    OK(uc_close(uc));
}

/* hashst 5, -8(1) is a reserved no-op before ISA 3.1. */
static void test_p9_hash_nop(void)
{
    uc_engine *uc = p9_open(0x7fe12da5);
    uint64_t r1 = data_start + 0x100;
    uint8_t mem[8];

    OK(uc_mem_write(uc, data_start + 0xf8, "\x11\x11\x11\x11\x11\x11\x11\x11", 8));
    OK(uc_reg_write(uc, UC_PPC_REG_1, &r1));
    p9_run(uc);
    OK(uc_mem_read(uc, data_start + 0xf8, mem, 8));
    TEST_CHECK(hook_count == 0 && mem[0] == 0x11 && mem[7] == 0x11);
    OK(uc_close(uc));
}

/* vrlwmi 3, 4, 5: a word's mask end is five bits; 0x3f is 31. */
static void test_p9_vrlwmi_word_fields(void)
{
    uc_engine *uc = p9_open(0x10642885);
    uint64_t hi, lo;

    set_vs(uc, 36, 0x1234567812345678ULL, 0x1234567812345678ULL);
    set_vs(uc, 37, 0x00003f0400003f04ULL, 0x00003f0400003f04ULL);
    set_vs(uc, 35, 0, 0);
    p9_run(uc);
    get_vs(uc, 35, &hi, &lo);
    TEST_CHECK(hi == 0x2345678123456781ULL && lo == 0x2345678123456781ULL);
    TEST_MSG("v3 %016" PRIx64 " %016" PRIx64, hi, lo);
    OK(uc_close(uc));
}

/* dtstsfi 1, 33, 2: UIM is six bits, so 33 against the two digits of 12
 * is greater, not 1 against them. */
static void test_p9_dtstsfi_uim(void)
{
    uc_engine *uc = p9_open(0xeca11546);
    uint64_t f2 = 0x2238000000000012ULL;
    uint32_t cr = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_CR, &cr));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR2, &f2));
    p9_run(uc);
    OK(uc_reg_read(uc, UC_PPC_REG_CR, &cr));
    TEST_CHECK(((cr >> 24) & 0xf) == 0x4);
    TEST_MSG("cr 0x%08x", cr);
    OK(uc_close(uc));
}

/* denbcd 0, 3, 4 of an invalid digit gives the default NaN. */
static void test_p9_denbcd_invalid(void)
{
    uc_engine *uc = p9_open(0xec602684);
    uint64_t f4 = 0xf, f3 = 0;
    uint32_t fpscr = 0;

    OK(uc_reg_write(uc, UC_PPC_REG_FPSCR, &fpscr));
    OK(uc_reg_write(uc, UC_PPC_REG_FPR4, &f4));
    p9_run(uc);
    OK(uc_reg_read(uc, UC_PPC_REG_FPR3, &f3));
    TEST_CHECK(f3 == 0x7c00000000000000ULL);
    TEST_MSG("f3 %016" PRIx64, f3);
    OK(uc_close(uc));
}

/* Decimal operands that are not valid: a digit or a sign that is none, a
 * signalling NaN, a result with an exponent that is too large. FEX says that
 * the invalid operation is enabled, whatever the rounding mode, and then
 * denbcd and denbcdq leave the target as it is. */
static void test_p9_decimal_invalid(void)
{
    enum {
        VE = 0x80,
        Invalid = 0xa0000100,    /* FX, VX and VXCVI */
        Enabled = 0xe0000180,    /* and FEX, with VE */
        Signalling = 0xa1000000, /* FX, VX and VXSNAN */
    };
    static const uint64_t old = 0x1111222233334444, nan = 0x7c00000000000000;
    static const struct {
        const char *name;
        uint32_t insn;
        uint64_t b;
        uint32_t fpscr, flags;
        uint64_t want[2];
    } rows[] = {
        {"denbcd 1, +1234",
         0xec502684,
         0x1234c,
         0,
         0,
         {0x2238000000000534, old}},
        {"denbcd 1, digit a", 0xec502684, 0x12a4c, 0, Invalid, {nan, old}},
        {"denbcd 0, digit a", 0xec402684, 0xa, 0, Invalid, {nan, old}},
        {"denbcd 1, sign 7", 0xec502684, 0x12347, 0, Invalid, {nan, old}},
        {"denbcd 1, digit b, RN 1",
         0xec502684,
         0x12b4c,
         1,
         Invalid | 1,
         {nan, old}},
        {"denbcd 1, digit a, VE", 0xec502684, 0x12a4c, VE, Enabled, {old, old}},
        {"denbcd 0, digit b, VE", 0xec402684, 0xb, VE, Enabled, {old, old}},
        {"denbcd 1, sign 7, VE", 0xec502684, 0x12347, VE, Enabled, {old, old}},
        {"denbcdq 1, digit a", 0xfc502684, 0x12a4c, 0, Invalid, {nan, 0}},
        {"denbcdq 0, digit b, VE", 0xfc402684, 0xb, VE, Enabled, {old, old}},
        {"denbcdq 1, sign 7, VE", 0xfc502684, 0x12347, VE, Enabled, {old, old}},
        {"drrnd of a signalling NaN, RN 1",
         0xec432046,
         0x7e00000000000000,
         1,
         Signalling | 1,
         {nan, old}},
        {"drrnd of 12345e369 to four digits, RN 1",
         0xec432046,
         0x43fc0000000049c5,
         1,
         Invalid | 1,
         {nan, old}},
    };

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        uc_engine *uc = p9_open(rows[i].insn);
        uint32_t fpscr = rows[i].fpscr;
        uint64_t zero = 0, f2 = old, f3 = old;

        OK(uc_reg_write(uc, UC_PPC_REG_FPSCR, &fpscr));
        OK(uc_reg_write(uc, UC_PPC_REG_FPR2, &f2));
        OK(uc_reg_write(uc, UC_PPC_REG_FPR3, &f3));
        /* The low half of a quad operand is in the second register. */
        OK(uc_reg_write(uc, UC_PPC_REG_FPR4,
                        rows[i].insn >> 28 == 0xf ? &zero : &rows[i].b));
        OK(uc_reg_write(uc, UC_PPC_REG_FPR5, &rows[i].b));
        p9_run(uc);
        OK(uc_reg_read(uc, UC_PPC_REG_FPR2, &f2));
        OK(uc_reg_read(uc, UC_PPC_REG_FPR3, &f3));
        OK(uc_reg_read(uc, UC_PPC_REG_FPSCR, &fpscr));
        /* FPRF describes the result of the valid one. */
        fpscr &= ~0x1f000u;
        TEST_CHECK(f2 == rows[i].want[0] && f3 == rows[i].want[1] &&
                   fpscr == rows[i].flags);
        TEST_MSG("%s: %016" PRIx64 " %016" PRIx64 ", FPSCR %08x", rows[i].name,
                 f2, f3, fpscr);
        OK(uc_close(uc));
    }
}

/* vinsertd 3, 4, 9: an index past the last doubleword inserts nothing. */
static void test_p9_vinsertd_out_of_range(void)
{
    uc_engine *uc = p9_open(0x106923cd);
    uint64_t hi, lo;

    set_vs(uc, 35, 0x1111, 0x2222);
    set_vs(uc, 36, 0x3333, 0x4444);
    p9_run(uc);
    get_vs(uc, 35, &hi, &lo);
    TEST_CHECK(hook_count == 0 && hi == 0x1111 && lo == 0x2222);
    TEST_MSG("v3 %016" PRIx64 " %016" PRIx64, hi, lo);
    OK(uc_close(uc));
}

/* vnmsubfp 3, 4, 5, 6 in non-Java mode treats a denormal VRB as zero:
 * -(0 * 1 - 0) is -0. */
static void test_p9_vnmsubfp_nj(void)
{
    uc_engine *uc = p9_open(0x1064316f);
    uint64_t hi, lo;

    set_vs(uc, 36, 0, 0);
    set_vs(uc, 37, 0x3f8000003f800000ULL, 0x3f8000003f800000ULL);
    set_vs(uc, 38, 0x000fffff000fffffULL, 0x000fffff000fffffULL);
    p9_run(uc);
    get_vs(uc, 35, &hi, &lo);
    TEST_CHECK(hi == 0x8000000080000000ULL && lo == 0x8000000080000000ULL);
    TEST_MSG("v3 %016" PRIx64 " %016" PRIx64, hi, lo);
    OK(uc_close(uc));
}

/* The priority hints, or rs,rs,rs, which spin loops use, ended the run
 * after them: QEMU halts there to let other vCPUs run. */
static void test_p9_priority_hints(void)
{
    static const uint32_t code[] = {
        0x7c210b78, /* or 1,1,1: low priority */
        0x7c421378, /* or 2,2,2: medium priority */
        0x7f7bdb78, /* or 27,27,27: yield */
        0x38630001, /* addi 3,3,1 */
    };
    uint8_t bytes[sizeof(code)];
    uc_engine *uc;
    uint64_t r3 = 0, pc = 0;

    for (size_t i = 0; i < sizeof(code) / sizeof(code[0]); i++) {
        bytes[4 * i] = code[i] >> 24;
        bytes[4 * i + 1] = code[i] >> 16;
        bytes[4 * i + 2] = code[i] >> 8;
        bytes[4 * i + 3] = code[i];
    }
    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_PPC64_POWER9_V2_0));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, bytes, sizeof(bytes)));
    OK(uc_reg_write(uc, UC_PPC_REG_3, &r3));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(bytes), 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_3, &r3));
    OK(uc_reg_read(uc, UC_PPC_REG_PC, &pc));
    TEST_CHECK(r3 == 1 && pc == code_start + sizeof(bytes));
    TEST_MSG("r3 %llu pc %llx", (unsigned long long)r3, (unsigned long long)pc);
    OK(uc_close(uc));
}

/* slbfee. looks for the segment of an address and says in CR0 whether it is
 * there. */
static void test_p9_slbfee(void)
{
    const uint32_t slbmte = 0x7c602324, slbfee = 0x7c6027a7; /* r3, r4 */
    const uint64_t segment = 0x50000000, vsid = 0x123400;
    uc_engine *uc = p9_open(slbfee);

    for (int there = 0; there < 2; there++) {
        uint64_t r3 = vsid, r4 = segment | 1 << 27 | 3;
        uint32_t cr0 = 0;

        if (there) {
            const uint32_t code = BEINT32(slbmte);

            OK(uc_mem_write(uc, code_start + 4, &code, 4));
            OK(uc_reg_write(uc, UC_PPC_REG_3, &r3));
            OK(uc_reg_write(uc, UC_PPC_REG_4, &r4));
            OK(uc_emu_start(uc, code_start + 4, code_start + 8, 0, 0));
        }
        r3 = 0xdead;
        r4 = segment;
        OK(uc_reg_write(uc, UC_PPC_REG_3, &r3));
        OK(uc_reg_write(uc, UC_PPC_REG_4, &r4));
        p9_run(uc);
        OK(uc_reg_read(uc, UC_PPC_REG_3, &r3));
        OK(uc_reg_read(uc, UC_PPC_REG_CR0, &cr0));
        TEST_CHECK(r3 == (there ? vsid : 0) && (cr0 >> 1 & 1) == there &&
                   !hook_count);
        TEST_MSG("%s entry: r3 %" PRIx64 ", CR0 %x, %d interrupts",
                 there ? "an" : "no", r3, cr0, hook_count);
    }
    OK(uc_close(uc));
}

TEST_LIST = {
    {"test_p9_slbfee", test_p9_slbfee},
    {"test_p9_priority_hints", test_p9_priority_hints},
    {"test_p9_scalar_results_clear_dw1", test_p9_scalar_results_clear_dw1},
    {"test_p9_vector_leaves_fi", test_p9_vector_leaves_fi},
    {"test_p9_xvcvdpsp_pairs", test_p9_xvcvdpsp_pairs},
    {"test_p9_xscvdpsxds_saturates", test_p9_xscvdpsxds_saturates},
    {"test_p9_xsmaxcdp_registers", test_p9_xsmaxcdp_registers},
    {"test_p9_xscmpudp_unordered", test_p9_xscmpudp_unordered},
    {"test_p9_mffsl_ni", test_p9_mffsl_ni},
    {"test_p9_divde", test_p9_divde},
    {"test_p9_decode", test_p9_decode},
    {"test_p9_addex_no_record", test_p9_addex_no_record},
    {"test_p9_vmsumudm", test_p9_vmsumudm},
    {"test_p9_addg6s", test_p9_addg6s},
    {"test_p9_bcd_assist", test_p9_bcd_assist},
    {"test_p9_lxvwsx", test_p9_lxvwsx},
    {"test_p9_hash_nop", test_p9_hash_nop},
    {"test_p9_vrlwmi_word_fields", test_p9_vrlwmi_word_fields},
    {"test_p9_dtstsfi_uim", test_p9_dtstsfi_uim},
    {"test_p9_denbcd_invalid", test_p9_denbcd_invalid},
    {"test_p9_decimal_invalid", test_p9_decimal_invalid},
    {"test_p9_vinsertd_out_of_range", test_p9_vinsertd_out_of_range},
    {"test_p9_vnmsubfp_nj", test_p9_vnmsubfp_nj},
    {NULL, NULL}};
