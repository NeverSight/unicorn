/* TriCore traps and context lists, NeverD contributors, 2026-12-26.
 * Licensed under the same terms as the Unicorn unit tests. Expected values
 * follow the TriCore TC1.6P/E architecture manual, volumes 1 and 2. */
#include "unicorn_test.h"

#define CODE_AT 0x80000000u
#define DATA_AT 0xd0000000u
#define PC0 (CODE_AT + 0x1000)
#define BTV (CODE_AT + 0x2000)
#define ISP (DATA_AT + 0x1000)
#define CSA (DATA_AT + 0x20000)
/* Supervisor mode, call depth counting off */
#define PSW0 0x00000b7fu

/* The entry of the handler of a trap class. */
#define HANDLER(class) (BTV + ((class) << 5))

typedef struct {
    int reg;
    uint32_t value;
} RegValue;

/* The link word of a context save area, in the format of FCX. */
static uint32_t csa_link(uint32_t addr)
{
    return ((addr >> 28) & 0xf) << 16 | ((addr & 0x0fffffff) >> 6);
}

/* INSNS at PC0, the trap vectors at BTV, eight free context save areas with
 * LCX at the seventh, and the given registers. */
static uc_engine *prepare(const void *insns, size_t len, const RegValue *regs,
                          size_t nregs)
{
    const RegValue all[] = {{UC_TRICORE_REG_PSW, PSW0},
                            {UC_TRICORE_REG_BTV, BTV},
                            {UC_TRICORE_REG_ISP, ISP},
                            {UC_TRICORE_REG_FCX, csa_link(CSA)},
                            {UC_TRICORE_REG_LCX, csa_link(CSA + 64 * 6)}};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_mem_map(uc, CODE_AT, 0x10000, UC_PROT_ALL));
    OK(uc_mem_map(uc, DATA_AT, 0x40000, UC_PROT_ALL));
    OK(uc_mem_write(uc, PC0, insns, len));
    for (int i = 0; i < 7; i++) {
        const uint32_t next = csa_link(CSA + 64 * (i + 1));

        OK(uc_mem_write(uc, CSA + 64 * i, &next, sizeof(next)));
    }
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        OK(uc_reg_write(uc, all[i].reg, &all[i].value));
    }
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

/* trapv and trapsv trap if PSW.V and PSW.SV are set, with TIN 1 and 2 of class
 * 5, and are done with if the flag is clear. */
static void test_tricore_trapv(void)
{
#define V (1u << 30)
#define SV (1u << 29)
    static const struct {
        const char *name;
        uint32_t insn, flags, tin;
    } rows[] = {{"trapv", 0x0500000d, V, 1},      {"trapv", 0x0500000d, SV, 0},
                {"trapv", 0x0500000d, 0, 0},      {"trapsv", 0x0540000d, SV, 2},
                {"trapsv", 0x0540000d, V, 0},     {"trapsv", 0x0540000d, 0, 0},
                {"trapsv", 0x0540000d, V | SV, 2}};
#undef V
#undef SV

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const uint8_t mov_d2_7[] = {0x82, 0x72};
        const RegValue psw = {UC_TRICORE_REG_PSW, PSW0 | rows[i].flags};
        uc_engine *uc = prepare(&rows[i].insn, 4, &psw, 1);
        uint32_t pc;

        OK(uc_mem_write(uc, PC0 + 4, mov_d2_7, sizeof(mov_d2_7)));
        OK(uc_emu_start(uc, PC0, HANDLER(5), 0, 2));
        pc = reg(uc, UC_TRICORE_REG_PC);
        if (rows[i].tin) {
            TEST_CHECK(pc == HANDLER(5) &&
                       reg(uc, UC_TRICORE_REG_D15) == rows[i].tin &&
                       reg(uc, UC_TRICORE_REG_A11) == PC0);
        } else {
            TEST_CHECK(pc == PC0 + 6 && reg(uc, UC_TRICORE_REG_D2) == 7);
        }
        TEST_MSG("%s with PSW %08x: PC %08x, D15 %x", rows[i].name, psw.value,
                 pc, reg(uc, UC_TRICORE_REG_D15));
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_tricore_trapv", test_tricore_trapv}, {NULL, NULL}};
