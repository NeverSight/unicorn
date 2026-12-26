/* Original tests of exceptions that UC_HOOK_INSN_INVALID deals with, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "unicorn_test.h"

enum { Code = 0x1000, Size = 0x1000 };

/* The instruction at Code raises an exception that is told to the hooks of
 * invalid instructions. The one at NEXT adds 1 to a register that is 0. */
static const struct row {
    const char *name;
    uc_arch arch;
    int mode, cpu;
    int pc, reg;
    const char *code;
    unsigned size, next;
} rows[] = {
#define RISCV32 UC_ARCH_RISCV, UC_MODE_RISCV32, -1, UC_RISCV_REG_PC
#define RISCV64 UC_ARCH_RISCV, UC_MODE_RISCV64, -1, UC_RISCV_REG_PC
    /* ebreak or c.ebreak; c.addi a0, 1 */
    {"riscv32 ebreak", RISCV32, UC_RISCV_REG_A0, "\x73\x00\x10\x00\x05\x05", 6,
     4},
    {"riscv32 c.ebreak", RISCV32, UC_RISCV_REG_A0, "\x02\x90\x05\x05", 4, 2},
    {"riscv64 ebreak", RISCV64, UC_RISCV_REG_A0, "\x73\x00\x10\x00\x05\x05", 6,
     4},
    {"riscv64 c.ebreak", RISCV64, UC_RISCV_REG_A0, "\x02\x90\x05\x05", 4, 2},
    /* bx r2, to the next instruction without the Thumb bit; adds r1, #1. The
     * exception is raised behind the branch. */
    {"cortex-m3 in the ARM state", UC_ARCH_ARM, UC_MODE_THUMB,
     UC_CPU_ARM_CORTEX_M3, UC_ARM_REG_PC, UC_ARM_REG_R1, "\x10\x47\x01\x31", 4,
     2},
};

static struct {
    const struct row *row;
    bool answer;
    unsigned calls;
} h;

static uint64_t entry(const struct row *row, uint64_t at)
{
    return at | (row->arch == UC_ARCH_ARM);
}

static bool on_invalid(uc_engine *uc, void *user_data)
{
    const uint64_t pc = entry(h.row, Code + h.row->next);

    /* The second call is one too many: it ends the run. */
    if (++h.calls > 1 || !h.answer) {
        return false;
    }
    OK(uc_reg_write(uc, h.row->pc, &pc));
    return true;
}

static void test_invalid_handled(void)
{
    for (size_t i = 0; i < 2 * sizeof(rows) / sizeof(rows[0]); i++) {
        const struct row *row = &rows[i / 2];
        const uint32_t next = Code + row->next;
        uint64_t value = 0, pc = 0;
        uc_engine *uc;
        uc_hook hook;
        uc_err err;

        if (!uc_arch_supported(row->arch)) {
            continue;
        }
        h.row = row;
        h.answer = i % 2;
        h.calls = 0;
        OK(uc_open(row->arch, row->mode, &uc));
        if (row->cpu >= 0) {
            OK(uc_ctl_set_cpu_model(uc, row->cpu));
            OK(uc_reg_write(uc, UC_ARM_REG_R2, &next));
        }
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, row->code, row->size));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INSN_INVALID, on_invalid, NULL, 1,
                       0));
        err = uc_emu_start(uc, entry(row, Code), Code + row->size, 0, 0);
        OK(uc_reg_read(uc, row->reg, &value));
        OK(uc_reg_read(uc, row->pc, &pc));
        TEST_CHECK(h.calls == 1 && value == h.answer &&
                   err == (h.answer ? UC_ERR_OK : UC_ERR_INSN_INVALID) &&
                   (!h.answer || pc == Code + row->size));
        TEST_MSG("%s, %shandled: %s, %u calls, PC %x, %u additions", row->name,
                 h.answer ? "" : "not ", uc_strerror(err), h.calls,
                 (unsigned)pc, (unsigned)value);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_invalid_handled", test_invalid_handled}, {NULL, NULL}};
