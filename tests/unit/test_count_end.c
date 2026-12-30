/* Original tests of where a run with a limit ends, on every target, NeverD
 * contributors, 2026-12-26. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "run_targets.h"

enum { Code = 0x4000, Page = 0x4000, Most = 5 };

struct events {
    unsigned blocks, insns, fetches;
    bool waits; /* a block was reported, and none of its instructions yet */
    unsigned lost;
};

static void on_block(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    struct events *seen = user_data;

    (void)uc;
    (void)address;
    (void)size;
    seen->blocks++;
    seen->lost += seen->waits;
    seen->waits = true;
}

static void on_insn(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    struct events *seen = user_data;

    (void)uc;
    (void)address;
    (void)size;
    seen->insns++;
    seen->waits = false;
}

static bool on_fetch(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    struct events *seen = user_data;

    (void)uc;
    (void)type;
    (void)address;
    (void)size;
    (void)value;
    seen->fetches++;
    return false;
}

/* The run ends behind its last instruction. The next one need not exist, and
 * nobody is told that it does not. */
static void test_nothing_behind(void)
{
    static const char *const hooks[] = {"no hook", "a code hook",
                                        "a block hook"};

    FOREACH_RUN_TARGET(t)
    {
        for (unsigned i = 0; i < 3 * Most * 2; i++) {
            const unsigned kind = i % 3, count = i / 3 % Most + 1;
            const bool cached = i >= 3 * Most;
            const uint64_t begin = Code + Page - count * t->size;
            struct events seen = {0};
            uc_engine *uc;
            uc_hook hh;

            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            run_target_fill(t, uc, begin, count);
            OK(uc_hook_add(uc, &hh, UC_HOOK_MEM_FETCH_INVALID, on_fetch, &seen,
                           1, 0));
            if (kind == 1) {
                OK(uc_hook_add(uc, &hh, UC_HOOK_CODE, on_insn, &seen, 1, 0));
            } else if (kind == 2) {
                OK(uc_hook_add(uc, &hh, UC_HOOK_BLOCK, on_block, &seen, 1, 0));
            }
            for (int run = 0; run <= cached; run++) {
                uc_err err;
                uint64_t reg, pc;

                memset(&seen, 0, sizeof(seen));
                run_target_write(uc, t->reg, 0);
                err = uc_emu_start(uc, begin | t->isa_bit, 0, 0, count);
                reg = run_target_read(uc, t->reg);
                pc = run_target_read(uc, t->pc);
                TEST_CHECK(err == UC_ERR_OK && reg == count &&
                           pc == Code + Page && !seen.fetches &&
                           seen.insns == (kind == 1 ? count : 0) &&
                           (seen.blocks != 0) == (kind == 2));
                TEST_MSG("%s, %u instructions with %s, run %d: %s, register "
                         "%u, PC %x, %u instructions, %u blocks and %u "
                         "fetches told",
                         t->name, count, hooks[kind], run, uc_strerror(err),
                         (unsigned)reg, (unsigned)pc, seen.insns, seen.blocks,
                         seen.fetches);
            }
            OK(uc_close(uc));
        }
    }
}

static void go_there(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    const struct run_target *t = user_data;

    (void)address;
    (void)size;
    run_target_write(uc, t->pc, (Code + Page) | t->isa_bit);
}

/* Nor need the address exist at which a run ends, however the run gets there:
 * straight on, or at a PC that a callback has written. */
static void test_end_not_mapped(void)
{
    FOREACH_RUN_TARGET(t)
    {
        for (unsigned i = 0; i < 12; i++) {
            const bool written = i % 2, exits = i / 2 % 2;
            const unsigned count = i / 4 * 2; /* 0, 2 or 4 */
            const uint64_t end = Code + Page;
            const uint64_t begin = end - 3 * t->size;
            struct events seen = {0};
            uc_engine *uc;
            uc_hook hh;

            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            run_target_fill(t, uc, begin, 3);
            OK(uc_hook_add(uc, &hh, UC_HOOK_MEM_FETCH_INVALID, on_fetch, &seen,
                           1, 0));
            if (written) {
                /* In front of the second instruction, which is skipped. */
                OK(uc_hook_add(uc, &hh, UC_HOOK_CODE, go_there, (void *)t,
                               begin + t->size, begin + t->size));
            }
            if (exits) {
                uint64_t addresses[] = {end, end + 0x1000};

                OK(uc_ctl_exits_enable(uc));
                OK(uc_ctl_set_exits(uc, addresses, 2));
            }
            for (int run = 0; run < 2; run++) {
                const unsigned want = written ? 1 : count == 2 ? 2 : 3;
                const uint64_t stop =
                    written || count != 2 ? end : end - t->size;
                uc_err err;
                uint64_t reg, pc;

                memset(&seen, 0, sizeof(seen));
                run_target_write(uc, t->reg, 0);
                err = uc_emu_start(uc, begin | t->isa_bit, end, 0, count);
                reg = run_target_read(uc, t->reg);
                pc = run_target_read(uc, t->pc);
                TEST_CHECK(err == UC_ERR_OK && reg == want && pc == stop &&
                           !seen.fetches);
                TEST_MSG("%s, %s, %s, limit %u, run %d: %s, register %u and "
                         "not %u, PC %x and not %x, %u fetches told",
                         t->name, written ? "a PC written" : "straight on",
                         exits ? "uc_ctl exits" : "until", count, run,
                         uc_strerror(err), (unsigned)reg, want, (unsigned)pc,
                         (unsigned)stop, seen.fetches);
            }
            OK(uc_close(uc));
        }
    }
}

/* The last instruction turns address translation on, and no page table has
 * the next address: only an instruction there could fault. */
static void test_end_not_translated(void)
{
    static const struct {
        const char *name;
        uc_arch arch;
        int mode, reg, pc;
        uint64_t bits; /* to set in what the register holds, if that is READ */
        int read;
        const char *code;
        unsigned size;
    } rows[] = {
        {"x86-16 mov cr0, eax", UC_ARCH_X86, UC_MODE_16, UC_X86_REG_EAX,
         UC_X86_REG_EIP, 0x80000001, UC_X86_REG_CR0, "\x0f\x22\xc0", 3},
        {"x86-32 mov cr0, eax", UC_ARCH_X86, UC_MODE_32, UC_X86_REG_EAX,
         UC_X86_REG_EIP, 0x80000001, UC_X86_REG_CR0, "\x0f\x22\xc0", 3},
        {"arm mcr p15, 0, r0, c1, c0, 0", UC_ARCH_ARM, UC_MODE_ARM,
         UC_ARM_REG_R0, UC_ARM_REG_PC, 1, 0, "\x10\x0f\x01\xee", 4},
        {"arm64 msr sctlr_el1, x0", UC_ARCH_ARM64, UC_MODE_ARM,
         UC_ARM64_REG_X0, UC_ARM64_REG_PC, 1, 0, "\x00\x10\x18\xd5", 4},
        {"ppc32 mtmsr r3", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN,
         UC_PPC_REG_3, UC_PPC_REG_PC, 0x20, UC_PPC_REG_MSR,
         "\x7c\x60\x01\x24", 4},
        {"s390x stosm 0(%r2), 4", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN,
         UC_S390X_REG_R2, UC_S390X_REG_PC, Code + 0x100, 0,
         "\xad\x04\x20\x00", 4},
        {"sparc64 stxa %o0, [%g0] 0x45", UC_ARCH_SPARC,
         UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, UC_SPARC_REG_O0,
         UC_SPARC_REG_PC, 4, 0, "\xd0\xf0\x08\xa0", 4},
    };
    static const char *const hooks[] = {"no hook", "a code hook",
                                        "a block hook"};

    for (size_t i = 0; i < 6 * sizeof(rows) / sizeof(rows[0]); i++) {
        const size_t r = i / 6;
        const unsigned kind = i % 3, count = i / 3 % 2;
        const uint64_t end = Code + rows[r].size;
        struct events seen = {0};
        uint64_t value = 0;
        uc_engine *uc;
        uc_hook hh;
        uc_err err;
        uint64_t pc;

        if (!uc_arch_supported(rows[r].arch)) {
            continue;
        }
        OK(uc_open(rows[r].arch, rows[r].mode, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, rows[r].code, rows[r].size));
        if (kind == 1) {
            OK(uc_hook_add(uc, &hh, UC_HOOK_CODE, on_insn, &seen, 1, 0));
        } else if (kind == 2) {
            OK(uc_hook_add(uc, &hh, UC_HOOK_BLOCK, on_block, &seen, 1, 0));
        }
        if (rows[r].read) {
            value = run_target_read(uc, rows[r].read);
        }
        run_target_write(uc, rows[r].reg, value | rows[r].bits);
        if (rows[r].arch == UC_ARCH_SPARC) {
            /* That ASI needs privilege. */
            value = run_target_read(uc, UC_SPARC_REG_PSTATE);
            run_target_write(uc, UC_SPARC_REG_PSTATE, value | 4);
        }
        err = uc_emu_start(uc, Code, count ? 0 : end, 0, count);
        pc = run_target_read(uc, rows[r].pc);
        TEST_CHECK(err == UC_ERR_OK && pc == end);
        TEST_MSG("%s with %s, %s: %s, PC %x and not %x", rows[r].name,
                 hooks[kind], count ? "one instruction" : "up to the next one",
                 uc_strerror(err), (unsigned)pc, (unsigned)end);
        OK(uc_close(uc));
    }
}

/* A block that is reported is entered. The loop's blocks are linked to each
 * other, so that none of them but the first is looked up. */
static void test_blocks_entered(void)
{
    FOREACH_RUN_TARGET(t)
    {
        struct events seen = {0};
        uc_engine *uc;
        uc_hook hh;

        OK(uc_open(t->arch, t->mode, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        run_target_fill(t, uc, Code, 2);
        OK(uc_mem_write(uc, Code + 2 * t->size, t->loop, t->loop_size));
        OK(uc_hook_add(uc, &hh, UC_HOOK_CODE, on_insn, &seen, 1, 0));
        OK(uc_hook_add(uc, &hh, UC_HOOK_BLOCK, on_block, &seen, 1, 0));
        for (unsigned count = 20; count > 0; count--) {
            uc_err err;

            memset(&seen, 0, sizeof(seen));
            err = uc_emu_start(uc, Code | t->isa_bit, 0, 0, count);
            seen.lost += seen.waits;
            TEST_CHECK(err == UC_ERR_OK && seen.blocks && !seen.lost);
            TEST_MSG("%s, %u instructions: %s, %u blocks and %u instructions "
                     "told, %u of the blocks not entered",
                     t->name, count, uc_strerror(err), seen.blocks, seen.insns,
                     seen.lost);
        }
        OK(uc_close(uc));
    }
}

/* A row of instructions makes several blocks: the callbacks of the first
 * instruction of all change where the run ends. A block that has been
 * translated passes the new end, or halts at the old one. */
enum { Row = 1100, Early = 8, Late = 700 };

typedef struct Ends {
    const struct run_target *t;
    int way;
    bool armed;
    unsigned beyond; /* the end that uc_emu_start is given */
} Ends;

enum { ListChanges, ListBegins, ListEnds, ListForNextRun, EndWays };

static uint64_t row_pc(const struct run_target *t, unsigned instruction)
{
    return Code + (uint64_t)instruction * t->size;
}

static void set_exit(uc_engine *uc, const struct run_target *t,
                     unsigned instruction)
{
    const uint64_t address = row_pc(t, instruction);

    OK(uc_ctl_set_exits(uc, &address, 1));
}

static void on_row(uc_engine *uc, uint64_t address, uint32_t size,
                   void *user_data)
{
    Ends *ends = user_data;

    if (address != Code) {
        ends->beyond++;
        OK(uc_emu_stop(uc));
    } else if (ends->armed) {
        switch (ends->way) {
        case ListBegins:
            OK(uc_ctl_exits_enable(uc));
            /* fall through */
        case ListChanges:
            set_exit(uc, ends->t, Late);
            break;
        case ListEnds:
            OK(uc_ctl_exits_disable(uc));
            break;
        case ListForNextRun:
            set_exit(uc, ends->t, Early);
            break;
        }
    }
}

static void test_ends_set_in_callback(void)
{
    FOREACH_RUN_TARGET(t)
    {
        static const unsigned expected[] = {Late, Late, Row, Early};
        Ends ends = {t};

        for (ends.way = 0; ends.way < EndWays; ends.way++) {
            uint64_t reg, pc;
            uc_engine *uc;
            uc_hook hook;

            TEST_CASE_("%s, way %d", t->name, ends.way);
            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
            run_target_fill(t, uc, Code, Row);
            /* where a run goes that misses its end */
            OK(uc_mem_write(uc, row_pc(t, Row), t->loop, t->loop_size));
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_row, &ends, Code, Code));
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_row, &ends,
                           row_pc(t, Row), row_pc(t, Row)));
            if (ends.way != ListBegins) {
                OK(uc_ctl_exits_enable(uc));
                set_exit(uc, t, ends.way == ListEnds ? Late : Row);
            }
            ends.armed = false;
            for (int run = 0; run < 100; run++) {
                OK(uc_emu_start(uc, Code | t->isa_bit, row_pc(t, Row), 0, 0));
            }
            for (int run = 0; run < 3; run++) {
                /* The callback of this run changes the end, which holds for
                 * it, or for the next one if it is so early. */
                ends.armed = run == 0;
                ends.beyond = 0;
                run_target_write(uc, t->reg, 0);
                OK(uc_emu_start(uc, Code | t->isa_bit, row_pc(t, Row), 0, 0));
                if (run == 0 && ends.way == ListForNextRun) {
                    continue;
                }
                reg = run_target_read(uc, t->reg);
                pc = run_target_read(uc, t->pc);
                TEST_CHECK(pc == row_pc(t, expected[ends.way]) &&
                           (reg & 0xffff) == expected[ends.way] &&
                           !ends.beyond);
                TEST_MSG("run %d: %u instructions and not %u, at %llx, %u told "
                         "behind the end",
                         run, (unsigned)reg, expected[ends.way],
                         (unsigned long long)pc, ends.beyond);
            }
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_nothing_behind", test_nothing_behind},
             {"test_end_not_mapped", test_end_not_mapped},
             {"test_end_not_translated", test_end_not_translated},
             {"test_blocks_entered", test_blocks_entered},
             {"test_ends_set_in_callback", test_ends_set_in_callback},
             {NULL, NULL}};
