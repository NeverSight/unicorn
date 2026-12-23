/* Original exit block reuse regression for the targets other than x86,
 * NeverD contributors, 2026-12-23. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

/* Code written through uc_mem_write over translated code runs as written,
 * with the same exit or away from any exit, on targets whose instructions
 * add one to a register in four bytes. */
static const uint64_t Code = 0x1000, Other = 0x3000;

struct target {
    const char *name;
    uc_arch arch;
    uc_mode mode;
    uint32_t inc; /* adds one to reg, little-endian word */
    int reg, pc;
};

static const struct target targets[] = {
    {"arm64", UC_ARCH_ARM64, UC_MODE_ARM, 0x91000400, UC_ARM64_REG_X0,
     UC_ARM64_REG_PC},
    {"arm", UC_ARCH_ARM, UC_MODE_ARM, 0xe2800001, UC_ARM_REG_R0,
     UC_ARM_REG_PC},
    {"mips", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN,
     0x24420001, UC_MIPS_REG_2, UC_MIPS_REG_PC},
    {"riscv64", UC_ARCH_RISCV, UC_MODE_RISCV64, 0x00150513,
     UC_RISCV_REG_A0, UC_RISCV_REG_PC},
};

static void on_block(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    (*(unsigned *)user_data)++;
}

static uc_engine *open_engine(const struct target *t, bool insn_hook,
                              unsigned *calls)
{
    uc_engine *uc = NULL;
    uc_hook hook;
    uint32_t incs[4] = {t->inc, t->inc, t->inc, t->inc};

    OK(uc_open(t->arch, t->mode, &uc));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, Other, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, incs, sizeof(incs)));
    OK(uc_mem_write(uc, Other, incs, sizeof(incs)));
    OK(uc_hook_add(uc, &hook, insn_hook ? UC_HOOK_CODE : UC_HOOK_BLOCK,
                   on_block, calls, 1, 0));
    return uc;
}

/* Runs from begin to until and checks the register and the PC after. */
static void run(const struct target *t, uc_engine *uc, uint64_t begin,
                uint64_t until, uint64_t value)
{
    uint64_t got = 0, pc = 0;

    OK(uc_emu_start(uc, begin, until, 0, 0));
    OK(uc_reg_read(uc, t->reg, &got));
    OK(uc_reg_read(uc, t->pc, &pc));
    TEST_CHECK(got == value && pc == until);
    TEST_MSG("%s run %llx to %llx: value %llu, expected %llu; pc %llx",
             t->name, (unsigned long long)begin, (unsigned long long)until,
             (unsigned long long)got, (unsigned long long)value,
             (unsigned long long)pc);
}

/* New code at the same addresses runs, with the same exit. */
static void code_changes_between_runs(void)
{
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        const struct target *t = &targets[i];
        unsigned calls = 0;
        uc_engine *uc = open_engine(t, false, &calls);
        uint32_t nops[2] = {0, 0};

        if (t->arch == UC_ARCH_ARM64) {
            nops[0] = nops[1] = 0xd503201f;
        } else if (t->arch == UC_ARCH_ARM) {
            nops[0] = nops[1] = 0xe320f000;
        } else if (t->arch == UC_ARCH_RISCV) {
            nops[0] = nops[1] = 0x00000013;
        }
        run(t, uc, Code, Code + 8, 2);
        OK(uc_mem_write(uc, Code, nops, sizeof(nops)));
        run(t, uc, Code, Code + 8, 2);
        OK(uc_close(uc));
    }
}

/* A write to code that a block ending in a branch translated, away from
 * any exit: the next run translates the new code. */
static void write_invalidates_branch_block(void)
{
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        const struct target *t = &targets[i];
        unsigned calls = 0;
        uc_engine *uc = open_engine(t, false, &calls);
        uint32_t code[4] = {t->inc, 0, 0, t->inc}, nop = 0;

        /* Code + 4 branches to Code + 12; Code + 8 is a no-op, which is the
         * delay slot on MIPS. */
        if (t->arch == UC_ARCH_ARM64) {
            code[1] = 0x14000002;
            code[2] = nop = 0xd503201f;
        } else if (t->arch == UC_ARCH_ARM) {
            code[1] = 0xea000000;
            code[2] = nop = 0xe320f000;
        } else if (t->arch == UC_ARCH_MIPS) {
            code[1] = 0x10000001;
        } else {
            code[1] = 0x0080006f;
            code[2] = nop = 0x00000013;
        }
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        run(t, uc, Code, Code + 16, 2);
        OK(uc_mem_write(uc, Code, &nop, sizeof(nop)));
        run(t, uc, Code, Code + 16, 3);
        run(t, uc, Code, Code + 16, 4);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"code_changes_between_runs", code_changes_between_runs},
             {"write_invalidates_branch_block",
              write_invalidates_branch_block},
             {NULL, NULL}};
