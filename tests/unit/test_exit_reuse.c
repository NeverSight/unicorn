/* Original exit block reuse regression for the targets other than x86,
 * NeverD contributors, 2026-12-23; runs that end where a page begins,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A top-level run keeps the blocks translated for its exit, so that the
 * next run with the same exit need not translate them again. Every run
 * must still stop exactly at its own exit and run through any other.
 * test_x86_exit_reuse covers x86; these are the scenarios on targets whose
 * instructions add one to a register in four bytes. */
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

static void exits_move(bool insn_hook)
{
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        const struct target *t = &targets[i];
        unsigned calls = 0;
        uc_engine *uc = open_engine(t, insn_hook, &calls);

        run(t, uc, Code, Code + 8, 2);
        run(t, uc, Code, Code + 8, 4);
        /* Through the last exit, and to an exit inside the old blocks. */
        run(t, uc, Code, Code + 16, 8);
        run(t, uc, Code, Code + 12, 11);
        run(t, uc, Code, Code + 12, 14);
        /* From the last exit, then back to an earlier one. */
        run(t, uc, Code + 12, Code + 16, 15);
        run(t, uc, Code, Code + 8, 17);
        /* A run that starts at its exit runs nothing. */
        run(t, uc, Code + 8, Code + 8, 17);
        run(t, uc, Code, Code + 8, 19);
        OK(uc_close(uc));
    }
}

static void exits_move_with_block_hook(void) { exits_move(false); }

static void exits_move_with_insn_hook(void) { exits_move(true); }

/* A cache request at the last exit gets the instructions there, not the
 * halt of the last run; a run with that exit afterwards still stops. */
static void cache_request_at_exit(void)
{
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        const struct target *t = &targets[i];
        unsigned calls = 0;
        uc_engine *uc = open_engine(t, false, &calls);
        uc_tb tb;

        run(t, uc, Code, Code + 8, 2);
        OK(uc_ctl_request_cache(uc, Code + 8, &tb));
        TEST_CHECK(tb.pc == Code + 8 && tb.icount >= 2);
        TEST_MSG("%s block at %llx: %u instructions", t->name,
                 (unsigned long long)tb.pc, tb.icount);
        run(t, uc, Code, Code + 8, 4);
        run(t, uc, Code, Code + 16, 8);
        OK(uc_close(uc));
    }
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

/* A nested run with its own exit, from a hook of the outer run. */
static void on_nested(uc_engine *uc, uint64_t address, uint32_t size,
                      void *user_data)
{
    unsigned *calls = user_data;

    if (address == Code + 4 && !(*calls)++) {
        OK(uc_emu_start(uc, Other, Other + 8, 0, 0));
    }
}

static void nested_run_with_other_exit(void)
{
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        const struct target *t = &targets[i];
        unsigned blocks = 0, calls = 0;
        uc_engine *uc = open_engine(t, false, &blocks);
        uc_hook hook;

        run(t, uc, Code, Code + 8, 2);
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_nested, &calls, Code + 4,
                       Code + 4));
        /* Two adds of the outer run and two of the nested one. */
        run(t, uc, Code, Code + 8, 6);
        run(t, uc, Code, Code + 8, 8);
        run(t, uc, Other, Other + 12, 11);
        run(t, uc, Code, Code + 16, 15);
        OK(uc_close(uc));
    }
}

/* MIPS stops at a branch whose delay slot is the exit, with the branch
 * and its slot left to run together. */
static void mips_exit_in_delay_slot(void)
{
    static const uint32_t code[] = {
        0x24420001, /* addiu $2, $2, 1 */
        0x10000002, /* b Other + 16 */
        0x24420001, /* addiu $2, $2, 1 (delay slot) */
        0x24420001, /* addiu $2, $2, 1 (skipped) */
        0x24420001, /* addiu $2, $2, 1 (target) */
    };
    const struct target *t = &targets[2];
    unsigned calls = 0;
    uc_engine *uc = open_engine(t, false, &calls);
    uint64_t pc = 0, v2 = 0;

    OK(uc_mem_write(uc, Other, code, sizeof(code)));
    for (int round = 0; round < 2; round++) {
        OK(uc_emu_start(uc, Other, Other + 8, 0, 0));
        OK(uc_reg_read(uc, UC_MIPS_REG_PC, &pc));
        OK(uc_reg_read(uc, UC_MIPS_REG_2, &v2));
        TEST_CHECK(pc == Other + 4 && v2 == 1u + 4 * round);
        TEST_MSG("round %d: pc %llx, $2 %llu", round,
                 (unsigned long long)pc, (unsigned long long)v2);
        run(t, uc, Other, Other + 20, 4 + 4 * round);
    }
    OK(uc_close(uc));
}

/* An unconditional branch over OFFSET bytes. */
static uint32_t branch(const struct target *t, int32_t offset)
{
    const uint32_t imm = (uint32_t)offset;

    switch (t->arch) {
    case UC_ARCH_ARM64:
        return 0x14000000 | (imm >> 2 & 0x3ffffff);
    case UC_ARCH_ARM:
        return 0xea000000 | ((imm - 8) >> 2 & 0xffffff);
    case UC_ARCH_MIPS:
        return 0x10000000 | ((imm - 4) >> 2 & 0xffff);
    default: /* RISC-V's jal x0 */
        return (imm >> 20 & 1) << 31 | (imm >> 1 & 0x3ff) << 21 |
               (imm >> 11 & 1) << 20 | (imm >> 12 & 0xff) << 12 | 0x6f;
    }
}

struct nested_at_page {
    uint64_t page;
    bool done;
};

static void on_branch(uc_engine *uc, uint64_t address, uint32_t size,
                      void *user_data)
{
    struct nested_at_page *nested = user_data;

    if (!nested->done) {
        nested->done = true;
        OK(uc_emu_start(uc, nested->page + 12, nested->page, 0, 0));
    }
}

/* A run that jumps to its end at the first byte of a page. The halt there is
 * a block without bytes, and no other run may enter it, with or without
 * memory in front of the page. Nor may the run around a nested one. */
static void exit_at_page_start(void)
{
    static const uint64_t pages[] = {0x2000, 0x3000, 0};

    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        for (size_t j = 0; j < sizeof(pages) / sizeof(pages[0]); j++) {
            const struct target *t = &targets[i];
            const uint64_t page = pages[j];
            /* The zeros are the delay slots of MIPS, and unused elsewhere. */
            const uint32_t code[] = {
                t->inc, branch(t, (int32_t)(Code - page - 4)), 0,
                t->inc, branch(t, -16), 0,
            };
            const uint32_t to_page[] = {
                branch(t, (int32_t)(page - Code - 8)), 0,
            };
            struct nested_at_page nested = {page, false};
            unsigned calls = 0;
            uc_engine *uc = open_engine(t, false, &calls);
            uc_hook hook;

            if (page != Other) {
                OK(uc_mem_map(uc, page, 0x1000, UC_PROT_ALL));
            }
            OK(uc_mem_write(uc, page, code, sizeof(code)));
            OK(uc_mem_write(uc, Code + 8, to_page, sizeof(to_page)));
            run(t, uc, page + 12, page, 1);
            run(t, uc, page, Code + 4, 3);
            run(t, uc, page + 12, page, 4);
            run(t, uc, page + 12, Code + 4, 7);
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_branch, &nested,
                           Code + 8, Code + 8));
            run(t, uc, Code + 8, Code + 4, 10);
            TEST_CHECK(nested.done);
            run(t, uc, page, Code + 4, 12);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"exits_move_with_block_hook", exits_move_with_block_hook},
             {"exits_move_with_insn_hook", exits_move_with_insn_hook},
             {"cache_request_at_exit", cache_request_at_exit},
             {"code_changes_between_runs", code_changes_between_runs},
             {"write_invalidates_branch_block",
              write_invalidates_branch_block},
             {"nested_run_with_other_exit", nested_run_with_other_exit},
             {"mips_exit_in_delay_slot", mips_exit_in_delay_slot},
             {"exit_at_page_start", exit_at_page_start},
             {NULL, NULL}};
