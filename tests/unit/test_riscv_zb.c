/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original RISC-V Zba, Zbb, Zbc and Zbs test, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

static const uint64_t code_start = 0x10000;

static const uint32_t code[] = {
    0x20c5a533, /* sh1add a0, a1, a2 */
    0x08c586bb, /* add.uw a3, a1, a2 */
    0x40c5f733, /* andn a4, a1, a2 */
    0x60059793, /* clz a5, a1 */
    0x60259813, /* cpop a6, a1 */
    0x6b85d893, /* rev8 a7, a1 */
    0x2875d293, /* orc.b t0, a1 */
    0x6085d313, /* rori t1, a1, 8 */
    0x0ac593b3, /* clmul t2, a1, a2 */
    0x0ac5be33, /* clmulh t3, a1, a2 */
    0x28c59eb3, /* bset t4, a1, a2 */
    0x4bf5df13, /* bexti t5, a1, 63 */
    0x60c59fbb, /* rolw t6, a1, a2 */
    0x0845991b, /* slli.uw s2, a1, 4 */
};

static uint64_t reg(uc_engine *uc, int r)
{
    uint64_t v = 0;
    OK(uc_reg_read(uc, r, &v));
    return v;
}

/* The generic model has the bit manipulation extensions; they all raised
 * an illegal instruction exception. */
static void test_riscv_zb_any(void)
{
    static const struct {
        int reg;
        uint64_t value;
    } expect[] = {
        {UC_RISCV_REG_A0, 0x0000000f2468ad15ULL},
        {UC_RISCV_REG_A3, 0x0000000f1234569dULL},
        {UC_RISCV_REG_A4, 0x8000000012345658ULL},
        {UC_RISCV_REG_A5, 0},
        {UC_RISCV_REG_A6, 14},
        {UC_RISCV_REG_A7, 0x7856341200000080ULL},
        {UC_RISCV_REG_T0, 0xff000000ffffffffULL},
        {UC_RISCV_REG_T1, 0x7880000000123456ULL},
        {UC_RISCV_REG_T2, 0x6f2f10aa1c6fc098ULL},
        {UC_RISCV_REG_T3, 0x0000000780000012ULL},
        {UC_RISCV_REG_T4, 0x8000002012345678ULL},
        {UC_RISCV_REG_T5, 1},
        {UC_RISCV_REG_T6, 0x00000000468acf02ULL},
        {UC_RISCV_REG_S2, 0x0000000123456780ULL},
    };
    uc_engine *uc;
    uint64_t a1 = 0x8000000012345678ULL, a2 = 0x0000000f00000025ULL;

    OK(uc_open(UC_ARCH_RISCV, UC_MODE_RISCV64, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_RISCV64_ANY));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le_words(uc, code_start, code, sizeof(code) / sizeof(*code));
    OK(uc_reg_write(uc, UC_RISCV_REG_A1, &a1));
    OK(uc_reg_write(uc, UC_RISCV_REG_A2, &a2));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    for (size_t i = 0; i < sizeof(expect) / sizeof(expect[0]); i++) {
        TEST_CHECK(reg(uc, expect[i].reg) == expect[i].value);
        TEST_MSG("%zu: %016llx, expected %016llx", i,
                 (unsigned long long)reg(uc, expect[i].reg),
                 (unsigned long long)expect[i].value);
    }
    OK(uc_close(uc));
}

/* The SiFive U54 has none of them: the first is illegal. */
static void test_riscv_zb_u54(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_RISCV, UC_MODE_RISCV64, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_RISCV64_SIFIVE_U54));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le_words(uc, code_start, code, sizeof(code) / sizeof(*code));
    uc_assert_err(UC_ERR_EXCEPTION,
                  uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_close(uc));
}

/* RV32 has its own encodings of REV8 and ZEXT.H, and 32-bit counts. */
static void test_riscv_zb_rv32(void)
{
    static const uint32_t code32[] = {
        0x6985d893, /* rev8 a7, a1 */
        0x0805c833, /* zext.h a6, a1 */
        0x60059793, /* clz a5, a1 */
        0x6085d313, /* rori t1, a1, 8 */
        0x20c5c533, /* sh2add a0, a1, a2 */
    };
    uc_engine *uc;
    uint32_t a1 = 0x00345678, a2 = 0x100, v = 0;

    OK(uc_open(UC_ARCH_RISCV, UC_MODE_RISCV32, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_RISCV32_ANY));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le_words(uc, code_start, code32,
                         sizeof(code32) / sizeof(*code32));
    OK(uc_reg_write(uc, UC_RISCV_REG_A1, &a1));
    OK(uc_reg_write(uc, UC_RISCV_REG_A2, &a2));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code32), 0, 0));
    OK(uc_reg_read(uc, UC_RISCV_REG_A7, &v));
    TEST_CHECK(v == 0x78563400);
    OK(uc_reg_read(uc, UC_RISCV_REG_A6, &v));
    TEST_CHECK(v == 0x5678);
    OK(uc_reg_read(uc, UC_RISCV_REG_A5, &v));
    TEST_CHECK(v == 10);
    OK(uc_reg_read(uc, UC_RISCV_REG_T1, &v));
    TEST_CHECK(v == 0x78003456);
    OK(uc_reg_read(uc, UC_RISCV_REG_A0, &v));
    TEST_CHECK(v == 0xd15ae0);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_riscv_zb_any", test_riscv_zb_any},
             {"test_riscv_zb_u54", test_riscv_zb_u54},
             {"test_riscv_zb_rv32", test_riscv_zb_rv32},
             {NULL, NULL}};
