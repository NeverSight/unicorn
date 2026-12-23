/* Original TriCore instruction and state regression, NeverD contributors,
 * 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. Expected values
 * follow the TriCore TC1.6P/E instruction set manual. */
#include "unicorn_test.h"

static const uint64_t code = 0x80000000;
static const uint64_t data = 0xd0000000;
#define PC0 (code + 0x1000)
/* Supervisor mode, global register writes, call depth counting off */
#define PSW0 0x00000b7fu

typedef struct {
    int reg;
    uint32_t value;
} RegValue;

static uc_engine *open_tricore(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_mem_map(uc, code, 0x10000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data, 0x40000, UC_PROT_ALL));
    return uc;
}

/* Loads the instructions at PC0 and sets PSW and the given registers. */
static uc_engine *prepare(const void *insns, size_t len, const RegValue *regs,
                          size_t nregs)
{
    uc_engine *uc = open_tricore();
    uint32_t psw = PSW0;

    OK(uc_mem_write(uc, PC0, insns, len));
    OK(uc_reg_write(uc, UC_TRICORE_REG_PSW, &psw));
    for (size_t i = 0; i < nregs; i++) {
        OK(uc_reg_write(uc, regs[i].reg, &regs[i].value));
    }
    return uc;
}

/* Runs count instructions from PC0. */
static uc_engine *run(const void *insns, size_t len, const RegValue *regs,
                      size_t nregs, size_t count)
{
    uc_engine *uc = prepare(insns, len, regs, nregs);

    OK(uc_emu_start(uc, PC0, code + 0xfffe, 0, count));
    return uc;
}

static uint32_t reg(uc_engine *uc, int id)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, id, &value));
    return value;
}

/* ld.h d15, [a15]2: the 16-bit form scales its offset by 2, as st.h does. */
static void test_tricore_ld_h_short_offset(void)
{
    static const uint8_t insn[] = {0x8c, 0xf1};
    static const uint8_t bytes[] = {0x11, 0x22, 0x33, 0x44};
    RegValue regs[] = {{UC_TRICORE_REG_A15, (uint32_t)data + 0x100}};
    uc_engine *uc = prepare(insn, sizeof(insn), regs, 1);

    OK(uc_mem_write(uc, data + 0x100, bytes, sizeof(bytes)));
    OK(uc_emu_start(uc, PC0, code + 0xfffe, 0, 1));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D15) == 0x4433);
    OK(uc_close(uc));
}

/* dextr d4, d2, d3, pos takes the upper word of d2:d3 shifted left by pos.
 * With pos 0 that is d2. */
static uint32_t dextr(bool reg_pos, uint32_t pos)
{
    uint32_t insn = reg_pos ? 0x17u | 2u << 8 | 3u << 12 | 4u << 21 | 5u << 24 |
                                  4u << 28
                            : 0x77u | 2u << 8 | 3u << 12 | pos << 23 | 4u << 28;
    RegValue regs[] = {{UC_TRICORE_REG_D2, 0x12345678},
                       {UC_TRICORE_REG_D3, 0x9abcdef0},
                       {UC_TRICORE_REG_D5, pos}};
    uc_engine *uc = run(&insn, sizeof(insn), regs, 3, 1);
    uint32_t d4 = reg(uc, UC_TRICORE_REG_D4);

    OK(uc_close(uc));
    return d4;
}

static void test_tricore_dextr(void)
{
    TEST_CHECK(dextr(false, 0) == 0x12345678);
    TEST_CHECK(dextr(true, 0) == 0x12345678);
    TEST_CHECK(dextr(false, 8) == 0x3456789a);
    TEST_CHECK(dextr(true, 8) == 0x3456789a);
}

/* insert d4, d2, #7, d6, #4 and insert d4, d2, #7, e6: the field of
 * width 4 at the position in d6 is replaced by 7. imask e2, #7, d6, #4
 * builds the value and the mask at that position. */
static void test_tricore_insert_imask(void)
{
    uint32_t insert_rcrw = 0xd7u | 2u << 8 | 7u << 12 | 4u << 16 | 6u << 24 |
                           4u << 28;
    uint32_t insert_rcrr = 0x97u | 2u << 8 | 7u << 12 | 6u << 24 | 4u << 28;
    uint32_t imask = 0xd7u | 7u << 12 | 4u << 16 | 1u << 21 | 6u << 24 |
                     2u << 28;
    RegValue regs[] = {{UC_TRICORE_REG_D2, 0xffff0000},
                       {UC_TRICORE_REG_D6, 8},
                       {UC_TRICORE_REG_D7, 4},
                       {UC_TRICORE_REG_D4, 0}};
    uc_engine *uc;

    uc = run(&insert_rcrw, sizeof(insert_rcrw), regs, 4, 1);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == 0xffff0700);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D6) == 8);
    OK(uc_close(uc));

    uc = run(&insert_rcrr, sizeof(insert_rcrr), regs, 4, 1);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == 0xffff0700);
    OK(uc_close(uc));

    uc = run(&imask, sizeof(imask), regs + 1, 1, 1);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D2) == 0x700);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D3) == 0xf00);
    OK(uc_close(uc));
}

/* jli a11 and fcalli a11 jump to the old a11, then a11 holds the return
 * address. */
static void test_tricore_indirect_call_a11(void)
{
    uint32_t jli = 0x2du | 11u << 8 | 0x02u << 20;
    uint32_t fcalli = 0x2du | 11u << 8 | 0x01u << 20;
    RegValue regs[] = {{UC_TRICORE_REG_A11, (uint32_t)code + 0x2000},
                       {UC_TRICORE_REG_A10, (uint32_t)data + 0x1000}};
    uint32_t saved = 0;
    uc_engine *uc;

    uc = run(&jli, sizeof(jli), regs, 2, 1);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == code + 0x2000);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_A11) == PC0 + 4);
    OK(uc_close(uc));

    uc = run(&fcalli, sizeof(fcalli), regs, 2, 1);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == code + 0x2000);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_A11) == PC0 + 4);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_A10) == data + 0x1000 - 4);
    OK(uc_mem_read(uc, data + 0x1000 - 4, &saved, sizeof(saved)));
    TEST_CHECK(saved == code + 0x2000);
    OK(uc_close(uc));
}

/* mtcr psw, d5 sets PSW.RM; add.f d4, d3, d2 then rounds with it. */
static uint32_t add_f(uint32_t rm, uint32_t a, uint32_t b)
{
    uint32_t insns[] = {0xcdu | 5u << 8 | 0xfe04u << 12,
                        0x6bu | 2u << 8 | 1u << 16 | 2u << 20 | 3u << 24 |
                            4u << 28};
    RegValue regs[] = {{UC_TRICORE_REG_D2, a},
                       {UC_TRICORE_REG_D3, b},
                       {UC_TRICORE_REG_D5, PSW0 | rm << 24}};
    uc_engine *uc = run(insns, sizeof(insns), regs, 3, 2);
    uint32_t d4 = reg(uc, UC_TRICORE_REG_D4);

    OK(uc_close(uc));
    return d4;
}

/* 1.0 plus or minus 2^-30: only the directed modes round away. */
static void test_tricore_rounding_mode(void)
{
    TEST_CHECK(add_f(0, 0x3f800000, 0x30800000) == 0x3f800000);
    TEST_CHECK(add_f(1, 0x3f800000, 0x30800000) == 0x3f800001);
    TEST_CHECK(add_f(2, 0xbf800000, 0xb0800000) == 0xbf800001);
    TEST_CHECK(add_f(2, 0x3f800000, 0x30800000) == 0x3f800000);
    TEST_CHECK(add_f(3, 0x3f800000, 0x30800000) == 0x3f800000);
}

/* uc_ctl selects each TriCore model and refuses an unknown one. */
static void test_tricore_cpu_model(void)
{
    for (int model = 0; model < UC_CPU_TRICORE_ENDING; model++) {
        uc_engine *uc;
        uint32_t insn = 0x2du | 11u << 8 | 0x03u << 20; /* ji a11 */
        uint32_t a11 = (uint32_t)code + 0x2000;

        OK(uc_open(UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, model));
        OK(uc_mem_map(uc, code, 0x10000, UC_PROT_ALL));
        OK(uc_mem_write(uc, PC0, &insn, sizeof(insn)));
        OK(uc_reg_write(uc, UC_TRICORE_REG_A11, &a11));
        OK(uc_emu_start(uc, PC0, code + 0xfffe, 0, 1));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == a11);
        OK(uc_close(uc));
    }
    uc_engine *uc;
    OK(uc_open(UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, &uc));
    uc_assert_err(UC_ERR_ARG,
                  uc_ctl_set_cpu_model(uc, UC_CPU_TRICORE_ENDING));
    OK(uc_close(uc));
}

/* mtcr psw, d5; mfcr d6, psw: the read keeps every PSW.RM bit. */
static void test_tricore_mfcr_psw_keeps_rm(void)
{
    uint32_t insns[] = {0xcdu | 5u << 8 | 0xfe04u << 12,
                        0x4du | 0xfe04u << 12 | 6u << 28};

    for (uint32_t rm = 0; rm < 4; rm++) {
        RegValue regs[] = {{UC_TRICORE_REG_D5, PSW0 | rm << 24}};
        uc_engine *uc = run(insns, sizeof(insns), regs, 1, 2);

        TEST_CHECK((reg(uc, UC_TRICORE_REG_D6) >> 24 & 3) == rm);
        TEST_MSG("rm %u, psw 0x%08x", rm, reg(uc, UC_TRICORE_REG_D6));
        OK(uc_close(uc));
    }
}

/* addc d4, d2, d3 with the carry written through the PSW register, then
 * the carry it produces read back through it. */
static void test_tricore_psw_register_carry(void)
{
    uint32_t addc = 0x0bu | 2u << 8 | 3u << 12 | 0x05u << 20 | 4u << 28;
    RegValue regs[] = {{UC_TRICORE_REG_D2, 1}, {UC_TRICORE_REG_D3, 1}};
    uc_engine *uc = prepare(&addc, sizeof(addc), regs, 2);
    uint32_t psw = PSW0 | 1u << 31, ones = 0xffffffff, zero = 0;

    OK(uc_reg_write(uc, UC_TRICORE_REG_PSW, &psw));
    OK(uc_emu_start(uc, PC0, code + 0xfffe, 0, 1));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == 3);
    TEST_CHECK((reg(uc, UC_TRICORE_REG_PSW) >> 31) == 0);

    OK(uc_reg_write(uc, UC_TRICORE_REG_D2, &ones));
    OK(uc_reg_write(uc, UC_TRICORE_REG_PSW, &zero));
    OK(uc_emu_start(uc, PC0, code + 0xfffe, 0, 1));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == 0);
    TEST_CHECK((reg(uc, UC_TRICORE_REG_PSW) >> 31) == 1);
    OK(uc_close(uc));
}

/* The link word of a context save area, in FCX format. */
static uint32_t csa_link(uint32_t addr)
{
    return ((addr >> 28) & 0xf) << 16 | ((addr & 0x0fffffff) >> 6);
}

/* call: PCXI takes ICR.CCPN, ICR.IE and UL = 1 in the positions of the
 * model's ISA, and the address of the context save area. */
static uint32_t call_pcxi(int model, uint32_t icr)
{
    uint32_t call = 0x6du | 0x10u << 16;
    uint32_t csa = (uint32_t)data + 0x20000, psw = PSW0;
    uint32_t fcx = csa_link(csa), lcx = fcx + 7;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code, 0x10000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data, 0x40000, UC_PROT_ALL));
    OK(uc_mem_write(uc, PC0, &call, sizeof(call)));
    for (int i = 0; i < 8; i++) {
        uint32_t next = csa_link(csa + 64 * (i + 1));
        OK(uc_mem_write(uc, csa + 64 * i, &next, sizeof(next)));
    }
    OK(uc_reg_write(uc, UC_TRICORE_REG_PSW, &psw));
    OK(uc_reg_write(uc, UC_TRICORE_REG_FCX, &fcx));
    OK(uc_reg_write(uc, UC_TRICORE_REG_LCX, &lcx));
    OK(uc_reg_write(uc, UC_TRICORE_REG_ICR, &icr));
    OK(uc_emu_start(uc, PC0, code + 0xfffe, 0, 1));
    uint32_t pcxi = reg(uc, UC_TRICORE_REG_PCXI);
    OK(uc_close(uc));
    return pcxi ^ fcx;
}

static void test_tricore_call_pcxi_layout(void)
{
    /* TriCore 1.6: PCPN 29:22, PIE 21, UL 20; ICR.IE is bit 15. */
    TEST_CHECK(call_pcxi(UC_CPU_TRICORE_TC27X, 1u << 15 | 5) ==
               (5u << 22 | 1u << 21 | 1u << 20));
    /* TriCore 1.3: PCPN 31:24, PIE 23, UL 22; ICR.IE is bit 8. */
    TEST_CHECK(call_pcxi(UC_CPU_TRICORE_TC1797, 1u << 8 | 5) ==
               (5u << 24 | 1u << 23 | 1u << 22));
}

/* enable and disable set and clear the ICR.IE bit of the model's ISA. */
static void test_tricore_enable_disable(void)
{
    const struct {
        int model;
        uint32_t ie;
    } models[] = {{UC_CPU_TRICORE_TC27X, 1u << 15}, {UC_CPU_TRICORE_TC1797, 1u << 8}};
    uint32_t enable = 0x0300000d, disable = 0x0340000d;

    for (int i = 0; i < 2; i++) {
        uc_engine *uc;
        uint32_t icr = 0, psw = PSW0;

        OK(uc_open(UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, models[i].model));
        OK(uc_mem_map(uc, code, 0x10000, UC_PROT_ALL));
        OK(uc_mem_write(uc, PC0, &enable, sizeof(enable)));
        OK(uc_mem_write(uc, PC0 + 4, &disable, sizeof(disable)));
        OK(uc_reg_write(uc, UC_TRICORE_REG_PSW, &psw));
        OK(uc_reg_write(uc, UC_TRICORE_REG_ICR, &icr));
        OK(uc_emu_start(uc, PC0, code + 0xfffe, 0, 1));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_ICR) == models[i].ie);
        OK(uc_emu_start(uc, PC0 + 4, code + 0xfffe, 0, 1));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_ICR) == 0);
        OK(uc_close(uc));
    }
}

/* In one block: disable; mfcr d15, icr; or d15, #0xff; mtcr icr, d15;
 * enable. The priority written by mtcr stays, and enable sets IE. */
static void test_tricore_mtcr_icr_in_block(void)
{
    static const uint8_t insns[] = {0x0d, 0x00, 0x40, 0x03, 0x4d, 0xc0,
                                    0xe2, 0xff, 0x96, 0xff, 0xcd, 0xcf,
                                    0xe2, 0x0f, 0x0d, 0x00, 0x00, 0x03};
    RegValue regs[] = {{UC_TRICORE_REG_ICR, 0}};
    uc_engine *uc = prepare(insns, sizeof(insns), regs, 1);

    OK(uc_emu_start(uc, PC0, PC0 + sizeof(insns), 0, 0));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_ICR) == (1u << 15 | 0xff));
    TEST_MSG("icr 0x%08x", reg(uc, UC_TRICORE_REG_ICR));
    OK(uc_close(uc));
}

TEST_LIST = {{"test_tricore_ld_h_short_offset", test_tricore_ld_h_short_offset},
             {"test_tricore_mtcr_icr_in_block", test_tricore_mtcr_icr_in_block},
             {"test_tricore_call_pcxi_layout", test_tricore_call_pcxi_layout},
             {"test_tricore_enable_disable", test_tricore_enable_disable},
             {"test_tricore_psw_register_carry", test_tricore_psw_register_carry},
             {"test_tricore_mfcr_psw_keeps_rm", test_tricore_mfcr_psw_keeps_rm},
             {"test_tricore_cpu_model", test_tricore_cpu_model},
             {"test_tricore_rounding_mode", test_tricore_rounding_mode},
             {"test_tricore_indirect_call_a11", test_tricore_indirect_call_a11},
             {"test_tricore_insert_imask", test_tricore_insert_imask},
             {"test_tricore_dextr", test_tricore_dextr},
             {NULL, NULL}};
