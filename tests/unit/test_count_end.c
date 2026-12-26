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

TEST_LIST = {{"test_nothing_behind", test_nothing_behind},
             {"test_blocks_entered", test_blocks_entered},
             {NULL, NULL}};
