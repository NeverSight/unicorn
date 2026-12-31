/* Modified by NeverD contributors, 2026-12-31: TriCore memory byte order. */
/* Original TriCore instruction and state regression, NeverD contributors,
 * 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. Expected values
 * follow the TriCore TC1.6P/E instruction set manual. */
#include "test_guest_values.h"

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

static uc_engine *with_registers(const RegValue *regs, size_t nregs)
{
    uc_engine *uc = open_tricore();
    uint32_t psw = PSW0;

    OK(uc_reg_write(uc, UC_TRICORE_REG_PSW, &psw));
    for (size_t i = 0; i < nregs; i++) {
        OK(uc_reg_write(uc, regs[i].reg, &regs[i].value));
    }
    return uc;
}

/* Numeric instruction words need guest byte order. Byte sequences that
 * mix 16-bit and 32-bit instructions are written directly by their tests. */
static uc_engine *prepare(const uint32_t *insns, size_t len,
                          const RegValue *regs, size_t nregs)
{
    uc_engine *uc = with_registers(regs, nregs);

    TEST_ASSERT(len % sizeof(*insns) == 0);
    guest_write_le_words(uc, PC0, insns, len / sizeof(*insns));
    return uc;
}

/* Runs count instructions from PC0. */
static uc_engine *run(const uint32_t *insns, size_t len, const RegValue *regs,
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
    uc_engine *uc = with_registers(regs, 1);

    OK(uc_mem_write(uc, PC0, insn, sizeof(insn)));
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
    saved = guest_read_le32(uc, data + 0x1000 - 4);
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
        guest_write_le32(uc, PC0, insn);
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
    guest_write_le32(uc, PC0, call);
    for (int i = 0; i < 8; i++) {
        uint32_t next = csa_link(csa + 64 * (i + 1));
        guest_write_le32(uc, csa + 64 * i, next);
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
        guest_write_le32(uc, PC0, enable);
        guest_write_le32(uc, PC0 + 4, disable);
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
    uc_engine *uc = with_registers(regs, 1);

    OK(uc_mem_write(uc, PC0, insns, sizeof(insns)));
    OK(uc_emu_start(uc, PC0, PC0 + sizeof(insns), 0, 0));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_ICR) == (1u << 15 | 0xff));
    TEST_MSG("icr 0x%08x", reg(uc, UC_TRICORE_REG_ICR));
    OK(uc_close(uc));
}

/* A BO-format instruction: circular addressing of P[b], off10 bytes. */
static uint32_t bo(uint32_t op1, uint32_t op2, int a, int b, int32_t off10)
{
    uint32_t off = (uint32_t)off10 & 0x3ff;

    return op1 | a << 8 | b << 12 | (off & 0x3f) << 16 | op2 << 22 |
           (off >> 6) << 28;
}

#define BO_LD 0x29u
#define BO_ST 0xa9u
#define LD_H_CIRC 0x12u
#define LD_W_CIRC 0x14u
#define LD_D_CIRC 0x15u
#define ST_W_CIRC 0x14u
#define ST_D_CIRC 0x15u
#define CACHEA_I_CIRC 0x1eu

/* The circular buffer: halfword k holds 0x1000 + k, and the bytes after it
 * hold 0xeeee, which no access may read. */
#define CIRC_BUF ((uint32_t)data + 0x100)

static void fill_circ(uc_engine *uc, uint32_t length)
{
    uint16_t halves[64];

    for (uint32_t k = 0; k < 64; k++) {
        halves[k] = k < length / 2 ? 0x1000 + k : 0xeeee;
    }
    guest_write_le_halfwords(uc, CIRC_BUF, halves,
                             sizeof(halves) / sizeof(*halves));
}

static uint16_t half_at(uc_engine *uc, uint32_t offset)
{
    uint8_t bytes[2];

    OK(uc_mem_read(uc, CIRC_BUF + offset, bytes, sizeof(bytes)));
    return bytes[0] | bytes[1] << 8;
}

/* Runs one circular access of P[2] with the given length and index. */
static uc_engine *run_circ(uint32_t insn, uint32_t length, uint32_t index,
                           uint32_t d0, uint32_t d1)
{
    RegValue regs[] = {{UC_TRICORE_REG_A2, CIRC_BUF},
                       {UC_TRICORE_REG_A3, length << 16 | index},
                       {UC_TRICORE_REG_D0, d0},
                       {UC_TRICORE_REG_D1, d1}};
    uc_engine *uc = prepare(&insn, sizeof(insn), regs, 4);

    fill_circ(uc, length);
    OK(uc_emu_start(uc, PC0, PC0 + sizeof(insn), 0, 0));
    return uc;
}

/* The index algorithm and the examples of the manual's "Circular
 * Addressing": 25 halfwords, so the length is 50 bytes. The length is
 * added or subtracted once, not taken as a modulus. */
static void test_tricore_circular_index(void)
{
    static const struct {
        uint32_t length, index;
        int32_t off;
        uint32_t next;
    } cases[] = {{50, 48, 2, 0}, {50, 48, 4, 2}, {50, 4, -8, 46},
                 {50, 0, 0, 0},  {8, 0, 20, 12}, {8, 6, -2, 4}};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint32_t insn = bo(BO_LD, LD_H_CIRC, 4, 2, cases[i].off);
        uc_engine *uc = run_circ(insn, cases[i].length, cases[i].index, 0, 0);

        TEST_CHECK(reg(uc, UC_TRICORE_REG_A3) ==
                   (cases[i].length << 16 | cases[i].next));
        TEST_MSG("case %zu: a3 0x%08x", i, reg(uc, UC_TRICORE_REG_A3));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) ==
                   0x1000 + cases[i].index / 2);
        OK(uc_close(uc));
    }
}

/* An access that runs off the end of the buffer continues at its start, a
 * halfword at a time: a word loaded at the last halfword holds the last
 * element in its low half and the first in its high half. */
static void test_tricore_circular_end_case(void)
{
    uc_engine *uc;

    uc = run_circ(bo(BO_LD, LD_W_CIRC, 4, 2, 0), 8, 6, 0, 0);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == 0x10001003);
    TEST_MSG("ld.w d4 0x%08x", reg(uc, UC_TRICORE_REG_D4));
    OK(uc_close(uc));

    uc = run_circ(bo(BO_LD, LD_D_CIRC, 4, 2, 0), 16, 10, 0, 0);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == 0x10061005);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D5) == 0x10001007);
    TEST_MSG("ld.d e4 0x%08x%08x", reg(uc, UC_TRICORE_REG_D5),
             reg(uc, UC_TRICORE_REG_D4));
    OK(uc_close(uc));

    uc = run_circ(bo(BO_LD, LD_D_CIRC, 4, 2, 0), 8, 4, 0, 0);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == 0x10031002);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D5) == 0x10011000);
    OK(uc_close(uc));

    uc = run_circ(bo(BO_ST, ST_W_CIRC, 0, 2, 0), 8, 6, 0xaaaa5555, 0);
    TEST_CHECK(half_at(uc, 6) == 0x5555 && half_at(uc, 0) == 0xaaaa);
    TEST_CHECK(half_at(uc, 8) == 0xeeee && half_at(uc, 2) == 0x1001);
    OK(uc_close(uc));

    uc = run_circ(bo(BO_ST, ST_D_CIRC, 0, 2, 0), 8, 6, 0x22221111,
                  0x44443333);
    TEST_CHECK(half_at(uc, 6) == 0x1111 && half_at(uc, 0) == 0x2222);
    TEST_CHECK(half_at(uc, 2) == 0x3333 && half_at(uc, 4) == 0x4444);
    TEST_CHECK(half_at(uc, 8) == 0xeeee);
    OK(uc_close(uc));
}

static void count_read(uc_engine *uc, uc_mem_type type, uint64_t address,
                       int size, int64_t value, void *user_data)
{
    int *sizes = user_data;

    sizes[sizes[0] + 1 < 8 ? ++sizes[0] : 0] = size;
}

/* A word inside the buffer is still read with one access. */
static void test_tricore_circular_single_access(void)
{
    uint32_t insn = bo(BO_LD, LD_W_CIRC, 4, 2, 4);
    RegValue regs[] = {{UC_TRICORE_REG_A2, CIRC_BUF},
                       {UC_TRICORE_REG_A3, 8u << 16 | 2}};
    uc_engine *uc = prepare(&insn, sizeof(insn), regs, 2);
    int sizes[8] = {0};
    uc_hook hook;

    fill_circ(uc, 8);
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, count_read, sizes, CIRC_BUF,
                   CIRC_BUF + 0xff));
    OK(uc_emu_start(uc, PC0, PC0 + sizeof(insn), 0, 0));
    TEST_CHECK(sizes[0] == 1 && sizes[1] == 4);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == 0x10021001);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_A3) == (8u << 16 | 6));
    OK(uc_close(uc));
}

/* A circular buffer must start on a 64-bit boundary, hold a whole number
 * of accesses and have its index inside it: otherwise the access takes an
 * ALN trap (class 2, TIN 4) and changes no register. A zero length used to
 * divide by zero in the host. */
static void test_tricore_circular_aln_trap(void)
{
    static const struct {
        uint32_t insn, base, length, index;
    } cases[] = {
        {0, 0, 0, 0}, /* cachea.i */
        {1, 0, 0, 0}, /* st.d */
        {2, 0, 6, 0}, /* ld.w: 6 is not a multiple of 4 */
        {2, 4, 8, 0}, /* ld.w: the buffer starts off a 64-bit boundary */
        {2, 0, 8, 8}, /* ld.w: the index is not below the length */
        {3, 0, 12, 0}, /* ld.d: 12 is not a multiple of 8 */
    };
    const uint32_t insns[] = {bo(BO_ST, CACHEA_I_CIRC, 0, 2, 4),
                              bo(BO_ST, ST_D_CIRC, 0, 2, 4),
                              bo(BO_LD, LD_W_CIRC, 4, 2, 4),
                              bo(BO_LD, LD_D_CIRC, 4, 2, 4)};
    const uint32_t btv = (uint32_t)code + 0x2000;
    uint32_t csa = (uint32_t)data + 0x20000;
    uint32_t fcx = csa_link(csa), lcx = fcx + 7;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        RegValue regs[] = {
            {UC_TRICORE_REG_A2, CIRC_BUF + cases[i].base},
            {UC_TRICORE_REG_A3, cases[i].length << 16 | cases[i].index},
            {UC_TRICORE_REG_D4, 0x5a5a5a5a},
            {UC_TRICORE_REG_BTV, btv},
            {UC_TRICORE_REG_FCX, fcx},
            {UC_TRICORE_REG_LCX, lcx}};
        uc_engine *uc = prepare(&insns[cases[i].insn], 4, regs, 6);

        for (int k = 0; k < 8; k++) {
            uint32_t next = csa_link(csa + 64 * (k + 1));
            guest_write_le32(uc, csa + 64 * k, next);
        }
        fill_circ(uc, 64);
        OK(uc_emu_start(uc, PC0, btv + (2 << 5), 0, 0));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == btv + (2 << 5));
        TEST_MSG("case %zu: pc 0x%08x", i, reg(uc, UC_TRICORE_REG_PC));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_D15) == 4);
        TEST_CHECK(reg(uc, UC_TRICORE_REG_A11) == PC0);
        TEST_CHECK(reg(uc, UC_TRICORE_REG_A3) ==
                   (cases[i].length << 16 | cases[i].index));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == 0x5a5a5a5a);
        TEST_CHECK(half_at(uc, 0) == 0x1000);
        OK(uc_close(uc));
    }
}

/* syscall 0x12 enters the handler at BTV + (6 << 5) with TIN in D15, the
 * return address in A11 and interrupts disabled; rfe goes on behind the call
 * and gives D15 and ICR.IE back. */
static void test_tricore_syscall(void)
{
    static const struct {
        int model;
        uint32_t ie, syscon; /* ICR.IE and SYSCON.TS */
    } cases[] = {{UC_CPU_TRICORE_TC27X, 1u << 15, 0},
                 {UC_CPU_TRICORE_TC27X, 1u << 15, 1u << 4},
                 {UC_CPU_TRICORE_TC27X, 0, 0},
                 {UC_CPU_TRICORE_TC1797, 1u << 8, 0}};
    const uint32_t syscall = 0x008120ad, rfe = 0x01c0000d;
    const uint32_t btv = (uint32_t)code + 0x2000;
    const uint32_t handler = btv + (6 << 5);
    const uint32_t csa = (uint32_t)data + 0x20000, isp = (uint32_t)data + 0x100;
    const uint32_t fcx = csa_link(csa), lcx = fcx + 7;
    const uint32_t d15 = 0x5a5a5a5a, a11 = 0x12345678, psw = PSW0;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const uint32_t icr = cases[i].ie | 5;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, &uc));
        OK(uc_ctl_set_cpu_model(uc, cases[i].model));
        OK(uc_mem_map(uc, code, 0x10000, UC_PROT_ALL));
        OK(uc_mem_map(uc, data, 0x40000, UC_PROT_ALL));
        guest_write_le32(uc, PC0, syscall);
        guest_write_le32(uc, handler, rfe);
        for (int k = 0; k < 8; k++) {
            const uint32_t next = csa_link(csa + 64 * (k + 1));

            guest_write_le32(uc, csa + 64 * k, next);
        }
        OK(uc_reg_write(uc, UC_TRICORE_REG_PSW, &psw));
        OK(uc_reg_write(uc, UC_TRICORE_REG_SYSCON, &cases[i].syscon));
        OK(uc_reg_write(uc, UC_TRICORE_REG_FCX, &fcx));
        OK(uc_reg_write(uc, UC_TRICORE_REG_LCX, &lcx));
        OK(uc_reg_write(uc, UC_TRICORE_REG_BTV, &btv));
        OK(uc_reg_write(uc, UC_TRICORE_REG_ISP, &isp));
        OK(uc_reg_write(uc, UC_TRICORE_REG_ICR, &icr));
        OK(uc_reg_write(uc, UC_TRICORE_REG_D15, &d15));
        OK(uc_reg_write(uc, UC_TRICORE_REG_A11, &a11));

        for (int step = 0; step < 2; step++) {
            const uint32_t want[] = {step ? PC0 + 4 : handler,
                                     step ? d15 : 0x12,
                                     step ? a11 : PC0 + 4, step ? icr : 5};
            uint32_t got[4], ts;

            OK(uc_emu_start(uc, step ? handler : PC0, code + 0xfffe, 0, 1));
            got[0] = reg(uc, UC_TRICORE_REG_PC);
            got[1] = reg(uc, UC_TRICORE_REG_D15);
            got[2] = reg(uc, UC_TRICORE_REG_A11);
            got[3] = reg(uc, UC_TRICORE_REG_ICR);
            ts = reg(uc, UC_TRICORE_REG_PSW) >> 14 & 1;
            TEST_CHECK(!memcmp(got, want, sizeof(got)) &&
                       (step || ts == cases[i].syscon >> 4));
            TEST_MSG("case %zu, %s: PC %x, D15 %x, A11 %x, ICR %x, TS %u", i,
                     step ? "behind the call" : "in the handler", got[0],
                     got[1], got[2], got[3], ts);
        }
        OK(uc_close(uc));
    }
}

/* A result is rounded to a number that IEEE-754 has, and then a signed zero
 * takes the place of a denormal one: next to 2^-126 a result can be rounded up
 * to it. Every tiny result underflows, an exact one, too. */
static void test_tricore_denormal_results(void)
{
    /* mul.f d4, d2, d3; div.f d4, d2, d3; sub.f d4, d2, d3; madd.f and msub.f
     * d4, d5, d2, d3 */
    enum {
        MUL = 0x4041324b,
        DIV = 0x4051324b,
        SUB = 0x4231036b,
        MADD = 0x4561326b,
        MSUB = 0x4571326b
    };
    /* FS, FU and FX */
    const uint32_t tiny = 1u << 31 | 1u << 27 | 1u << 26;
    static const struct {
        const char *name;
        uint32_t insn, d2, d3;
        /* to nearest, up, down and to zero */
        uint32_t want[4];
        bool normal;
    } rows[] = {
        /* half way between the last denormal number and 2^-126 */
        {"mul.f", MUL, 0x00ffffff, 0x3f000000, {0x00800000, 0x00800000, 0, 0}},
        {"mul.f, negative",
         MUL,
         0x80ffffff,
         0x3f000000,
         {0x80800000, 0x80000000, 0x80800000, 0x80000000}},
        {"div.f", DIV, 0x00ffffff, 0x40000000, {0x00800000, 0x00800000, 0, 0}},
        {"madd.f",
         MADD,
         0x00ffffff,
         0x3f000000,
         {0x00800000, 0x00800000, 0, 0}},
        {"msub.f",
         MSUB,
         0x00ffffff,
         0x3f000000,
         {0x80800000, 0x80000000, 0x80800000, 0x80000000}},
        /* a denormal number, exactly */
        {"mul.f, 2^-127", MUL, 0x00800000, 0x3f000000, {0, 0, 0, 0}},
        {"sub.f, 2^-149", SUB, 0x00800001, 0x00800000, {0, 0, 0, 0}},
        {"sub.f, -2^-149",
         SUB,
         0x00800000,
         0x00800001,
         {0x80000000, 0x80000000, 0x80000000, 0x80000000}},
        /* 2^-126 is a number of the FPU. */
        {"mul.f, 2^-126",
         MUL,
         0x01000000,
         0x3f000000,
         {0x00800000, 0x00800000, 0x00800000, 0x00800000},
         true}};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        for (uint32_t rm = 0; rm < 4; rm++) {
            const uint32_t psw = PSW0 | rm << 24;
            const uint32_t want = psw | (rows[i].normal ? 0 : tiny);
            RegValue regs[] = {{UC_TRICORE_REG_PSW, psw},
                               {UC_TRICORE_REG_D2, rows[i].d2},
                               {UC_TRICORE_REG_D3, rows[i].d3}};
            uc_engine *uc = run(&rows[i].insn, 4, regs, 3, 1);
            const uint32_t d4 = reg(uc, UC_TRICORE_REG_D4);
            const uint32_t got = reg(uc, UC_TRICORE_REG_PSW);

            TEST_CHECK(d4 == rows[i].want[rm] && got == want);
            TEST_MSG("%s, mode %u: %08x, PSW %08x, not %08x, PSW %08x",
                     rows[i].name, rm, d4, got, rows[i].want[rm], want);
            OK(uc_close(uc));
        }
    }
}

/* updfl d2: D2[15:8] selects the flags and the bits of the rounding mode that
 * D2[7:0] replaces. The others stay as they are, and the next operation rounds
 * in the new mode. */
static void test_tricore_updfl(void)
{
    /* updfl d2; add.f d4, d5, d6 */
    static const uint32_t insns[] = {0x20c1024b, 0x4521066b};
    static const struct {
        uint32_t flags, d2, want;
    } rows[] = {{0xfc, 0x0000, 0xfc}, {0xfc, 0x80ff, 0xfc},
                {0xfc, 0xff00, 0},    {0xfc, 0x5400, 0xa8},
                {0x00, 0xa8ff, 0xa8}, {0x00, 0x00ff, 0},
                {0xff, 0x0300, 0xfc}, {0x00, 0x0301, 0x01},
                {0x01, 0x0302, 0x02}, {0x02, 0x0101, 0x03}};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        RegValue regs[] = {{UC_TRICORE_REG_PSW, PSW0 | rows[i].flags << 24},
                           {UC_TRICORE_REG_D2, rows[i].d2 | 0xabcd0000},
                           {UC_TRICORE_REG_D5, 0x3f800000},
                           {UC_TRICORE_REG_D6, 0x30800000}};
        uc_engine *uc = run(insns, sizeof(insns), regs, 4, 1);
        const uint32_t psw = reg(uc, UC_TRICORE_REG_PSW);
        /* 1 + 2^-30 is above 1 if it is rounded up. */
        const uint32_t sum = 0x3f800000 + ((rows[i].want & 3) == 1);
        uint32_t d4;

        TEST_CHECK(psw == (PSW0 | rows[i].want << 24));
        TEST_MSG("flags %02x, d2 %04x: PSW %08x", rows[i].flags, rows[i].d2,
                 psw);
        OK(uc_emu_start(uc, PC0 + 4, code + 0xfffe, 0, 1));
        d4 = reg(uc, UC_TRICORE_REG_D4);
        TEST_CHECK(d4 == sum);
        TEST_MSG("flags %02x, d2 %04x: sum %08x", rows[i].flags, rows[i].d2,
                 d4);
        OK(uc_close(uc));
    }
}

/* The conversions from floating point to unsigned integers and to fractions
 * with 31 bits, which saturate and set FI outside their range, and from such
 * fractions. A 9-bit exponent is taken from the second operand. */
static void test_tricore_conversions(void)
{
    /* ftou, ftouz, ftoq31, ftoq31z and q31tof d4, d2(, d3) */
    enum {
        FTOU = 0x4121024b,
        FTOUZ = 0x4171024b,
        FTOQ31 = 0x4111324b,
        FTOQ31Z = 0x4181324b,
        Q31TOF = 0x4151324b
    };
    /* the flags of an operation */
    enum { FI = 0xc0, FU = 0x88, FX = 0x84 };
    static const struct {
        const char *name;
        uint32_t insn, rm, d2, d3, want, flags;
    } rows[] = {
        {"ftou 2.5, to nearest", FTOU, 0, 0x40200000, 0, 2, FX},
        {"ftou 2.5, up", FTOU, 1, 0x40200000, 0, 3, FX},
        {"ftou 7", FTOU, 0, 0x40e00000, 0, 7, 0},
        {"ftou -0.25", FTOU, 0, 0xbe800000, 0, 0, FI},
        {"ftou -0", FTOU, 0, 0x80000000, 0, 0, 0},
        {"ftou 2^32 - 2^8", FTOU, 0, 0x4f7fffff, 0, 0xffffff00, 0},
        {"ftou 2^32", FTOU, 0, 0x4f800000, 0, 0xffffffff, FI},
        {"ftou NaN", FTOU, 0, 0x7fc00000, 0, 0, FI},
        {"ftouz 2.5, up", FTOUZ, 1, 0x40200000, 0, 2, FX},
        {"ftouz -0.25", FTOUZ, 0, 0xbe800000, 0, 0, FI},
        {"ftoq31 0.5", FTOQ31, 0, 0x3f000000, 0, 0x40000000, 0},
        {"ftoq31 2, 2", FTOQ31, 0, 0x40000000, 2, 0x40000000, 0},
        {"ftoq31 2^-31, -1", FTOQ31, 0, 0x30000000, 0xfffffbff, 2, 0},
        {"ftoq31 -1", FTOQ31, 0, 0xbf800000, 0, 0x80000000, 0},
        {"ftoq31 1", FTOQ31, 0, 0x3f800000, 0, 0x7fffffff, FI},
        {"ftoq31 -2", FTOQ31, 0, 0xc0000000, 0, 0x80000000, FI},
        {"ftoq31 NaN", FTOQ31, 0, 0x7fc00000, 0, 0, FI},
        {"ftoq31 2^-32, up", FTOQ31, 1, 0x2f800000, 0, 1, FX},
        {"ftoq31z 2^-32, up", FTOQ31Z, 1, 0x2f800000, 0, 0, FX},
        {"ftoq31z -2^-32, down", FTOQ31Z, 2, 0xaf800000, 0, 0, FX},
        {"q31tof 0.5", Q31TOF, 0, 0x40000000, 0, 0x3f000000, 0},
        {"q31tof -1, 3", Q31TOF, 0, 0x80000000, 3, 0xc1000000, 0},
        {"q31tof 1 - 2^-31", Q31TOF, 0, 0x7fffffff, 0, 0x3f800000, FX},
        {"q31tof 1 - 2^-31, down", Q31TOF, 2, 0x7fffffff, 0, 0x3f7fffff, FX},
        {"q31tof 0.5, -126", Q31TOF, 0, 0x40000000, 0x182, 0, FU | FX},
        {"q31tof 0.5, 255", Q31TOF, 0, 0x40000000, 0xff, 0x7f800000, FX}};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const uint32_t psw = PSW0 | rows[i].rm << 24;
        const uint32_t want = psw | rows[i].flags << 24;
        RegValue regs[] = {{UC_TRICORE_REG_PSW, psw},
                           {UC_TRICORE_REG_D2, rows[i].d2},
                           {UC_TRICORE_REG_D3, rows[i].d3}};
        uc_engine *uc = run(&rows[i].insn, 4, regs, 3, 1);
        const uint32_t d4 = reg(uc, UC_TRICORE_REG_D4);
        const uint32_t got = reg(uc, UC_TRICORE_REG_PSW);

        TEST_CHECK(d4 == rows[i].want && got == want);
        TEST_MSG("%s: %08x, PSW %08x, not %08x, PSW %08x", rows[i].name, d4,
                 got, rows[i].want, want);
        OK(uc_close(uc));
    }
}

/* disable d4 gives the old ICR.IE, and nothing else of ICR changes. */
static void test_tricore_disable_d(void)
{
    static const uint32_t disable_d4 = 0x03c0040d;

    for (uint32_t ie = 0; ie < 2; ie++) {
        RegValue regs[] = {{UC_TRICORE_REG_ICR, ie << 15 | 0x25},
                           {UC_TRICORE_REG_D4, 0xffffffff}};
        uc_engine *uc = run(&disable_d4, sizeof(disable_d4), regs, 2, 1);

        TEST_CHECK(reg(uc, UC_TRICORE_REG_D4) == ie);
        TEST_CHECK(reg(uc, UC_TRICORE_REG_ICR) == 0x25);
        OK(uc_close(uc));
    }
}

/* cachei.i [a2]4; cachei.i [a2+]4; cachei.i [+a2]4: there is no cache, but the
 * two last ones change the address register. */
static void test_tricore_cachei_i(void)
{
    static const uint32_t insns[] = {0x0a842089, 0x02842089, 0x06842089};
    static const uint32_t moved[] = {0, 4, 8};
    RegValue a2 = {UC_TRICORE_REG_A2, 0x100};
    uc_engine *uc = prepare(insns, sizeof(insns), &a2, 1);

    for (int i = 0; i < 3; i++) {
        OK(uc_emu_start(uc, PC0 + 4 * i, code + 0xfffe, 0, 1));
        TEST_CHECK(reg(uc, UC_TRICORE_REG_A2) == 0x100 + moved[i]);
        TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == PC0 + 4 * i + 4);
    }
    OK(uc_close(uc));
}

/* mov d2, 1; wait; mov d3, 2: the run ends behind the wait, and another one
 * goes on from there. */
static void test_tricore_wait(void)
{
    static const uint8_t insns[] = {0x82, 0x12, 0x0d, 0x00,
                                    0x80, 0x05, 0x82, 0x23};
    uc_engine *uc = with_registers(NULL, 0);

    OK(uc_mem_write(uc, PC0, insns, sizeof(insns)));
    OK(uc_emu_start(uc, PC0, code + 0xfffe, 0, 0));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D2) == 1);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D3) == 0);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == PC0 + 6);
    OK(uc_emu_start(uc, PC0 + 6, PC0 + 8, 0, 0));
    TEST_CHECK(reg(uc, UC_TRICORE_REG_D3) == 2);
    TEST_CHECK(reg(uc, UC_TRICORE_REG_PC) == PC0 + 8);
    OK(uc_close(uc));
}

/* Four steps of dvstep.u divide the 64 bits of e2 by d6. Shifted by a bit, a
 * partial remainder of 2^31 or more has 33 bits. */
static void test_tricore_dvstep_u(void)
{
    /* dvstep.u e2, e2, d6, four times */
    static const uint32_t insns[] = {0x22e0606b, 0x22e0606b, 0x22e0606b,
                                     0x22e0606b};
    static const struct {
        uint64_t dividend;
        uint32_t divisor;
    } rows[] = {
        {0x00000000ffffffff, 10},         {0x00000000ffffffff, 0xc0000000},
        {0x0000000100000000, 3},          {0x7fffffffffffffff, 0x80000000},
        {0x9000000080000000, 0xa0000000}, {0xfffffffe12345678, 0xffffffff}};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        RegValue regs[] = {
            {UC_TRICORE_REG_D2, (uint32_t)rows[i].dividend},
            {UC_TRICORE_REG_D3, (uint32_t)(rows[i].dividend >> 32)},
            {UC_TRICORE_REG_D6, rows[i].divisor}};
        uc_engine *uc = run(insns, sizeof(insns), regs, 3, 4);
        const uint32_t quotient = reg(uc, UC_TRICORE_REG_D2);
        const uint32_t remainder = reg(uc, UC_TRICORE_REG_D3);

        TEST_CHECK(quotient == rows[i].dividend / rows[i].divisor);
        TEST_CHECK(remainder == rows[i].dividend % rows[i].divisor);
        TEST_MSG("%016" PRIx64 " by %08x: %08x, %08x", rows[i].dividend,
                 rows[i].divisor, quotient, remainder);
        OK(uc_close(uc));
    }
}

/* insert with a field of each kind of operand, also with a field of no bits,
 * which leaves the first operand. e6 is {width, position}. */
static void test_tricore_insert(void)
{
    static const struct {
        const char *name;
        uint32_t insn, d6, d7, result;
    } rows[] = {{"insert d4, d2, 5, 3, 0", 0x418052b7, 0, 0, 0x12345678},
                {"insert d4, d2, d3, 3, 0", 0x41803237, 0, 0, 0x12345678},
                {"insert d4, d2, 5, d6, 0", 0x460052d7, 3, 0, 0x12345678},
                {"insert d4, d2, d3, d6, 0", 0x46003257, 3, 0, 0x12345678},
                {"insert d4, d2, 5, e6", 0x46005297, 3, 0, 0x12345678},
                {"insert d4, d2, d3, e6", 0x46003217, 3, 0, 0x12345678},
                {"insert d4, d2, d3, 0, 31", 0x401f3237, 0, 0, 0x7fffffff},
                {"insert d4, d2, d3, 31, 1", 0x4f813237, 0, 0, 0x92345678},
                {"insert d4, d2, 5, 28, 4", 0x4e0452b7, 0, 0, 0x52345678},
                {"insert d4, d2, 5, e6", 0x46005297, 28, 4, 0x52345678},
                {"insert d4, d2, d3, e6", 0x46003217, 4, 8, 0x12345ff8}};

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const RegValue regs[] = {{UC_TRICORE_REG_D2, 0x12345678},
                                 {UC_TRICORE_REG_D3, 0xffffffff},
                                 {UC_TRICORE_REG_D6, rows[i].d6},
                                 {UC_TRICORE_REG_D7, rows[i].d7}};
        uc_engine *uc = run(&rows[i].insn, 4, regs, 4, 1);
        const uint32_t result = reg(uc, UC_TRICORE_REG_D4);

        TEST_CHECK(result == rows[i].result);
        TEST_MSG("%s: %08x, not %08x", rows[i].name, result, rows[i].result);
        OK(uc_close(uc));
    }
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
             {"test_tricore_circular_index", test_tricore_circular_index},
             {"test_tricore_circular_end_case", test_tricore_circular_end_case},
             {"test_tricore_circular_single_access",
              test_tricore_circular_single_access},
             {"test_tricore_circular_aln_trap", test_tricore_circular_aln_trap},
             {"test_tricore_syscall", test_tricore_syscall},
             {"test_tricore_denormal_results", test_tricore_denormal_results},
             {"test_tricore_updfl", test_tricore_updfl},
             {"test_tricore_conversions", test_tricore_conversions},
             {"test_tricore_disable_d", test_tricore_disable_d},
             {"test_tricore_cachei_i", test_tricore_cachei_i},
             {"test_tricore_wait", test_tricore_wait},
             {"test_tricore_dvstep_u", test_tricore_dvstep_u},
             {"test_tricore_insert", test_tricore_insert},
             {NULL, NULL}};
