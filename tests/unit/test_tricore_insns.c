/* Original TriCore instruction regression, NeverD contributors, 2026-12-22.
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

TEST_LIST = {{"test_tricore_ld_h_short_offset", test_tricore_ld_h_short_offset},
             {NULL, NULL}};
