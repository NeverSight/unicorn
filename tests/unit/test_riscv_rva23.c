/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original RISC-V Zicond, Zimop, Zcmop, Zicbom, Zicboz, Zcb, Zfa, Zfhmin
 * and Zawrs test, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

static const uint64_t code_start = 0x10000;
static const uint64_t data_start = 0x20000;

static uint64_t reg(uc_engine *uc, int r)
{
    uint64_t v = 0;

    OK(uc_reg_read(uc, r, &v));
    return v;
}

static void set(uc_engine *uc, int r, uint64_t v)
{
    OK(uc_reg_write(uc, r, &v));
}

static uc_engine *open_hart(uc_mode mode, int model)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_RISCV, mode, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    return uc;
}

static uc_engine *open_rv(uc_mode mode, int model, const uint32_t *code,
                          size_t size)
{
    uc_engine *uc = open_hart(mode, model);

    guest_write_le_words(uc, code_start, code, size / sizeof(*code));
    return uc;
}

static uc_err run_word(uc_mode mode, int model, uint32_t word)
{
    uc_engine *uc = open_rv(mode, model, &word, sizeof(word));
    uc_err err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);

    OK(uc_close(uc));
    return err;
}

/* CZERO.EQZ and CZERO.NEZ, and the may-be-operations, which write 0 to rd
 * or, compressed, nothing. All raised an illegal instruction exception. */
static void test_riscv_zicond_zimop(void)
{
    static const uint32_t code[] = {
        0x0ec5d533, /* czero.eqz a0, a1, a2 */
        0x0ec5f6b3, /* czero.nez a3, a1, a2 */
        0x81c5c773, /* mop.r.0 a4, a1 */
        0xcec5c7f3, /* mop.rr.7 a5, a1, a2 */
        0x00016081, /* c.mop.1; c.nop */
    };

    for (int nonzero = 0; nonzero < 2; nonzero++) {
        uc_engine *uc = open_rv(UC_MODE_RISCV64, UC_CPU_RISCV64_ANY, code,
                                sizeof(code));
        const uint64_t a1 = 0x123456789abcdef0ULL;

        set(uc, UC_RISCV_REG_A1, a1);
        set(uc, UC_RISCV_REG_A2, nonzero ? 5 : 0);
        set(uc, UC_RISCV_REG_A4, 0x77);
        set(uc, UC_RISCV_REG_A5, 0x88);
        set(uc, UC_RISCV_REG_RA, 0x99);
        OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
        TEST_CHECK(reg(uc, UC_RISCV_REG_A0) == (nonzero ? a1 : 0));
        TEST_CHECK(reg(uc, UC_RISCV_REG_A3) == (nonzero ? 0 : a1));
        TEST_CHECK(reg(uc, UC_RISCV_REG_A4) == 0);
        TEST_CHECK(reg(uc, UC_RISCV_REG_A5) == 0);
        TEST_CHECK(reg(uc, UC_RISCV_REG_RA) == 0x99);
        OK(uc_close(uc));
    }
}

static void hook_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                       int size, int64_t value, void *user_data)
{
    int *writes = user_data;

    TEST_CHECK(size == 8 && value == 0);
    TEST_CHECK(address >= data_start + 0x40 && address < data_start + 0x80);
    (*writes)++;
}

/* CBO.ZERO clears the aligned 64-byte block through ordinary stores, which
 * memory hooks see; the cache-block management instructions do nothing. */
static void test_riscv_cbo(void)
{
    static const uint32_t code[] = {
        0x0045200f, /* cbo.zero (a0) */
        0x0015200f, /* cbo.clean (a0) */
        0x0025200f, /* cbo.flush (a0) */
        0x0005200f, /* cbo.inval (a0) */
    };
    uint8_t block[0x100];
    uc_engine *uc;
    uc_hook hook;
    int writes = 0;

    uc = open_rv(UC_MODE_RISCV64, UC_CPU_RISCV64_ANY, code, sizeof(code));
    memset(block, 0xaa, sizeof(block));
    OK(uc_mem_write(uc, data_start, block, sizeof(block)));
    set(uc, UC_RISCV_REG_A0, data_start + 0x4b);
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, hook_write, &writes, 1, 0));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    TEST_CHECK(writes == 8);
    OK(uc_mem_read(uc, data_start, block, sizeof(block)));
    for (int i = 0; i < (int)sizeof(block); i++) {
        TEST_CHECK(block[i] == (i >= 0x40 && i < 0x80 ? 0 : 0xaa));
        TEST_MSG("byte %d: %02x", i, block[i]);
    }
    OK(uc_close(uc));

    /* a block in unmapped memory is reported as for any store */
    uc = open_rv(UC_MODE_RISCV64, UC_CPU_RISCV64_ANY, code, 4);
    set(uc, UC_RISCV_REG_A0, 0x200000);
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_close(uc));
}

/* The compressed loads, stores and unary operations of Zcb. */
static void test_riscv_zcb(void)
{
    static const uint16_t memory_code[] = {
        0x816c, /* c.lbu a1, 3(a0) */
        0x8530, /* c.lhu a2, 2(a0) */
        0x8574, /* c.lh a3, 2(a0) */
        0x8958, /* c.sb a4, 1(a0) */
        0x8d3c, /* c.sh a5, 2(a0) */
        0x0001, /* c.nop */
    };
    static const uint16_t unary_code[] = {
        0x9de1, /* c.zext.b a1 */
        0x9e65, /* c.sext.b a2 */
        0x9ee9, /* c.zext.h a3 */
        0x9f6d, /* c.sext.h a4 */
        0x9ff1, /* c.zext.w a5 */
        0x9c75, /* c.not s0 */
        0x9cc9, /* c.mul s1, a0 */
        0x0001, /* c.nop */
    };
    static const uint8_t data[4] = {0x11, 0x22, 0x83, 0xf4};
    uint8_t after[4];
    uc_engine *uc;

    uc = open_hart(UC_MODE_RISCV64, UC_CPU_RISCV64_ANY);
    guest_write_le_halfwords(uc, code_start, memory_code,
                             sizeof(memory_code) / sizeof(*memory_code));
    OK(uc_mem_write(uc, data_start, data, sizeof(data)));
    set(uc, UC_RISCV_REG_A0, data_start);
    set(uc, UC_RISCV_REG_A4, 0x1234567855ULL);
    set(uc, UC_RISCV_REG_A5, 0x9abcdef0beefULL);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(memory_code), 0, 0));
    TEST_CHECK(reg(uc, UC_RISCV_REG_A1) == 0xf4);
    TEST_CHECK(reg(uc, UC_RISCV_REG_A2) == 0xf483);
    TEST_CHECK(reg(uc, UC_RISCV_REG_A3) == 0xfffffffffffff483ULL);
    OK(uc_mem_read(uc, data_start, after, sizeof(after)));
    TEST_CHECK(after[0] == 0x11 && after[1] == 0x55 && after[2] == 0xef &&
               after[3] == 0xbe);
    OK(uc_close(uc));

    uc = open_hart(UC_MODE_RISCV64, UC_CPU_RISCV64_ANY);
    guest_write_le_halfwords(uc, code_start, unary_code,
                             sizeof(unary_code) / sizeof(*unary_code));
    set(uc, UC_RISCV_REG_A1, 0x123456789abcdef0ULL);
    set(uc, UC_RISCV_REG_A2, 0x80);
    set(uc, UC_RISCV_REG_A3, 0xffff1234);
    set(uc, UC_RISCV_REG_A4, 0x8001);
    set(uc, UC_RISCV_REG_A5, 0xffffffff87654321ULL);
    set(uc, UC_RISCV_REG_S0, 0x00ff00ff00ff00ffULL);
    set(uc, UC_RISCV_REG_S1, 7);
    set(uc, UC_RISCV_REG_A0, 6);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(unary_code), 0, 0));
    TEST_CHECK(reg(uc, UC_RISCV_REG_A1) == 0xf0);
    TEST_CHECK(reg(uc, UC_RISCV_REG_A2) == 0xffffffffffffff80ULL);
    TEST_CHECK(reg(uc, UC_RISCV_REG_A3) == 0x1234);
    TEST_CHECK(reg(uc, UC_RISCV_REG_A4) == 0xffffffffffff8001ULL);
    TEST_CHECK(reg(uc, UC_RISCV_REG_A5) == 0x87654321);
    TEST_CHECK(reg(uc, UC_RISCV_REG_S0) == 0xff00ff00ff00ff00ULL);
    TEST_CHECK(reg(uc, UC_RISCV_REG_S1) == 42);
    OK(uc_close(uc));
}

/* Zfa and Zfhmin, and FMIN with a signaling NaN, which returns the number
 * from version 2.2 of the F extension on. One instruction per run, from the
 * same state; fflags holds what that instruction raised. */
static void test_riscv_zfa_zfhmin(void)
{
    enum { NV = 0x10, NX = 0x01 };
    static const struct {
        uint32_t insn;
        int reg;
        uint64_t value;
        uint64_t fflags;
    } cases[] = {
        {0xf0180553, UC_RISCV_REG_F10, 0xffffffff3f800000ULL, 0},  /* fli.s fa0, 1.0 */
        {0xf21f05d3, UC_RISCV_REG_F11, 0x7ff0000000000000ULL, 0},  /* fli.d fa1, inf */
        {0x28e6a653, UC_RISCV_REG_F12, 0xffffffff7fc00000ULL, 0},  /* fminm.s fa2, qNaN, 2 */
        {0x28e687d3, UC_RISCV_REG_F15, 0xffffffff40000000ULL, 0},  /* fmin.s fa5, qNaN, 2 */
        {0x28888853, UC_RISCV_REG_F16, 0xffffffff40400000ULL, NV}, /* fmin.s fa6, sNaN, 3 */
        {0x424904d3, UC_RISCV_REG_F9, 0x4000000000000000ULL, 0},   /* fround.d fs1, 2.5 */
        {0x425909d3, UC_RISCV_REG_F19, 0x4000000000000000ULL, NX}, /* froundnx.d fs3, 2.5 */
        {0xc28a1553, UC_RISCV_REG_A0, 5, NV},                      /* fcvtmod.w.d, 2^32 + 5.5 */
        {0xc28a95d3, UC_RISCV_REG_A1, (uint64_t)-3, NX},           /* fcvtmod.w.d, -3.75 */
        {0xa0e6c653, UC_RISCV_REG_A2, 0, 0},                       /* fleq.s qNaN, 2 */
        {0xa0e686d3, UC_RISCV_REG_A3, 0, NV},                      /* fle.s qNaN, 2 */
        {0x440bfb53, UC_RISCV_REG_F22, 0xffffffffffff3e00ULL, 0},  /* fcvt.h.s fs6, 1.5 */
        {0x402b0c53, UC_RISCV_REG_F24, 0xffffffff3fc00000ULL, 0},  /* fcvt.s.h fs8, fs6 */
        {0xe40b0753, UC_RISCV_REG_A4, 0x3e00, 0},                  /* fmv.x.h a4, fs6 */
        {0x00079c87, UC_RISCV_REG_F25, 0xffffffffffffbc00ULL, 0},  /* flh fs9, 0(a5) */
    };
    static const uint8_t half_minus_one[2] = {0x00, 0xbc};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_rv(UC_MODE_RISCV64, UC_CPU_RISCV64_ANY,
                                &cases[i].insn, 4);
        uint64_t mstatus = 0;

        /* the FPU on: mstatus.FS = Initial */
        OK(uc_reg_read(uc, UC_RISCV_REG_MSTATUS, &mstatus));
        set(uc, UC_RISCV_REG_MSTATUS, mstatus | (1ULL << 13));
        set(uc, UC_RISCV_REG_FCSR, 0);
        set(uc, UC_RISCV_REG_F13, 0xffffffff7fc00000ULL); /* quiet NaN */
        set(uc, UC_RISCV_REG_F14, 0xffffffff40000000ULL); /* 2.0f */
        set(uc, UC_RISCV_REG_F17, 0xffffffff7f800001ULL); /* signaling NaN */
        set(uc, UC_RISCV_REG_F8, 0xffffffff40400000ULL);  /* 3.0f */
        set(uc, UC_RISCV_REG_F18, 0x4004000000000000ULL); /* 2.5 */
        set(uc, UC_RISCV_REG_F20, 0x41f0000000580000ULL); /* 2^32 + 5.5 */
        set(uc, UC_RISCV_REG_F21, 0xc00e000000000000ULL); /* -3.75 */
        set(uc, UC_RISCV_REG_F23, 0xffffffff3fc00000ULL); /* 1.5f */
        set(uc, UC_RISCV_REG_F22, 0xffffffffffff3e00ULL); /* 1.5 in half */
        set(uc, UC_RISCV_REG_A5, data_start);
        OK(uc_mem_write(uc, data_start, half_minus_one, 2));
        OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
        TEST_CHECK(reg(uc, cases[i].reg) == cases[i].value);
        TEST_CHECK(reg(uc, UC_RISCV_REG_FFLAGS) == cases[i].fflags);
        TEST_MSG("case %u: %llx flags %llx", (unsigned)i,
                 (unsigned long long)reg(uc, cases[i].reg),
                 (unsigned long long)reg(uc, UC_RISCV_REG_FFLAGS));
        OK(uc_close(uc));
    }
}

/* WRS.NTO and WRS.STO return at once in machine mode and clear the
 * reservation, so a following store-conditional fails. */
static void test_riscv_zawrs(void)
{
    static const uint32_t with_wrs[] = {
        0x1005b52f, /* lr.d a0, (a1) */
        0x00d00073, /* wrs.nto */
        0x01d00073, /* wrs.sto */
        0x18d5b62f, /* sc.d a2, a3, (a1) */
    };
    static const uint32_t without_wrs[] = {
        0x1005b52f, /* lr.d a0, (a1) */
        0x00000013, /* nop */
        0x00000013, /* nop */
        0x18d5b62f, /* sc.d a2, a3, (a1) */
    };

    for (int wrs = 0; wrs < 2; wrs++) {
        uc_engine *uc = open_rv(UC_MODE_RISCV64, UC_CPU_RISCV64_ANY,
                                wrs ? with_wrs : without_wrs,
                                sizeof(with_wrs));
        const uint64_t initial = 0x1122334455667788ULL;
        uint64_t memory = 0;

        guest_write_le64(uc, data_start, initial);
        set(uc, UC_RISCV_REG_A1, data_start);
        set(uc, UC_RISCV_REG_A3, 0x99);
        OK(uc_emu_start(uc, code_start, code_start + sizeof(with_wrs), 0, 0));
        memory = guest_read_le64(uc, data_start);
        TEST_CHECK(reg(uc, UC_RISCV_REG_A0) == initial);
        TEST_CHECK(reg(uc, UC_RISCV_REG_A2) == (wrs ? 1 : 0));
        TEST_CHECK(memory == (wrs ? initial : 0x99));
        TEST_MSG("wrs %d: sc %llu memory %llx", wrs,
                 (unsigned long long)reg(uc, UC_RISCV_REG_A2),
                 (unsigned long long)memory);
        OK(uc_close(uc));
    }
}

/* The encodings around them stay reserved, and models without the
 * extensions still reject them. */
static void test_riscv_rva23_reserved(void)
{
    static const uint32_t reserved16[] = {
        0x00016101, /* c.addi16sp with a zero immediate */
        0x00016801, /* c.lui x16 with a zero immediate */
        0x00019000, /* quadrant 0, funct3 100, operation 100 */
        0x00018c40, /* c.sh with bit 6 set */
        0x00019c79, /* quadrant 1 unary operation 110 */
    };
    static const uint32_t extended[] = {
        0x0ec5d533, /* czero.eqz a0, a1, a2 */
        0x81c5c773, /* mop.r.0 a4, a1 */
        0x00016081, /* c.mop.1 */
        0x0045200f, /* cbo.zero (a0) */
        0x00019de1, /* c.zext.b a1 */
        0x00d00073, /* wrs.nto */
    };

    for (size_t i = 0; i < sizeof(reserved16) / sizeof(reserved16[0]); i++) {
        uc_assert_err(UC_ERR_EXCEPTION,
                      run_word(UC_MODE_RISCV64, UC_CPU_RISCV64_ANY,
                               reserved16[i]));
        TEST_MSG("reserved %08x", reserved16[i]);
    }
    /* c.lui x3 with a zero immediate is c.mop.3, which does nothing */
    OK(run_word(UC_MODE_RISCV64, UC_CPU_RISCV64_ANY, 0x00016181));
    for (size_t i = 0; i < sizeof(extended) / sizeof(extended[0]); i++) {
        uc_assert_err(UC_ERR_EXCEPTION,
                      run_word(UC_MODE_RISCV64, UC_CPU_RISCV64_SIFIVE_U54,
                               extended[i]));
        TEST_MSG("u54 %08x", extended[i]);
    }
    /* RV32 has CZERO but not C.ZEXT.W */
    OK(run_word(UC_MODE_RISCV32, UC_CPU_RISCV32_ANY, 0x0ec5d533));
    uc_assert_err(UC_ERR_EXCEPTION,
                  run_word(UC_MODE_RISCV32, UC_CPU_RISCV32_ANY, 0x00019ff1));
}

TEST_LIST = {{"test_riscv_zicond_zimop", test_riscv_zicond_zimop},
             {"test_riscv_cbo", test_riscv_cbo},
             {"test_riscv_zcb", test_riscv_zcb},
             {"test_riscv_zfa_zfhmin", test_riscv_zfa_zfhmin},
             {"test_riscv_zawrs", test_riscv_zawrs},
             {"test_riscv_rva23_reserved", test_riscv_rva23_reserved},
             {NULL, NULL}};
