/* Original tests of WFI hooks at the end of a run, NeverD contributors,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: PC and counter widths. */
#include "test_arm_values.h"

/* The place where a run ends is not a WFI. Hooks of WFI used to be told of
 * one there. */
enum { Code = 0x10000, Size = 0x1000, Count = 4 };

static const struct row {
    const char *name;
    uc_arch arch;
    int mode, model;
    int isa_bit; /* of the address that a run begins at */
    int insn, pc, counter;
    unsigned size;
    const char *add; /* one to the counter */
} rows[] = {
    {"ARM64", UC_ARCH_ARM64, UC_MODE_ARM, UC_CPU_ARM64_A72, 0,
     UC_ARM64_INS_WFI, UC_ARM64_REG_PC, UC_ARM64_REG_X0, 4, "\0\4\0\x91"},
    {"ARM", UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A15, 0,
     UC_ARM_INS_WFI, UC_ARM_REG_PC, UC_ARM_REG_R0, 4, "\1\0\x80\xe2"},
    {"Thumb", UC_ARCH_ARM, UC_MODE_THUMB, UC_CPU_ARM_CORTEX_A15, 1,
     UC_ARM_INS_WFI, UC_ARM_REG_PC, UC_ARM_REG_R0, 2, "\1\x30"},
};

static struct {
    unsigned calls;
    int answer; /* 1: in the place of the instruction */
} hooked;

static int on_wfi(uc_engine *uc, void *user_data)
{
    if (++hooked.calls == 5) {
        OK(uc_emu_stop(uc)); /* a failure does not hang the test */
    }
    return hooked.answer;
}

static void test_run_end_is_no_wfi(void)
{
    for (size_t i = 0; i < 2 * sizeof(rows) / sizeof(rows[0]); i++) {
        const struct row *row = &rows[i / 2];
        const uint64_t end = Code + Count * row->size, zero = 0;
        uint64_t pc = 0, count = 0;
        uc_engine *uc;
        uc_hook hook;

        if (!uc_arch_supported(row->arch)) {
            continue;
        }
        OK(uc_open(row->arch, row->mode, &uc));
        OK(uc_ctl_set_cpu_model(uc, row->model));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        for (int k = 0; k < 2 * Count; k++) {
            OK(uc_mem_write(uc, Code + k * row->size, row->add, row->size));
        }
        OK(uc_reg_write(uc, row->counter, &zero));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INSN, on_wfi, NULL, 1, 0,
                       row->insn));
        hooked.calls = 0;
        hooked.answer = i % 2;
        OK(uc_emu_start(uc, Code | (uint64_t)row->isa_bit, end, 0, 0));
        pc = arm_read_gpr(uc, row->arch, row->pc);
        count = arm_read_gpr(uc, row->arch, row->counter);
        TEST_CHECK(hooked.calls == 0 && pc == end && count == Count);
        TEST_MSG("%s, answer %d: %u calls, PC +%llx, %llu instructions",
                 row->name, hooked.answer, hooked.calls,
                 (unsigned long long)(pc - Code), (unsigned long long)count);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_run_end_is_no_wfi", test_run_end_is_no_wfi}, {NULL, NULL}};
