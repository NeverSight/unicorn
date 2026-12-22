/* Original exit block reuse regression, NeverD contributors, 2026-12-21.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A top-level run keeps the blocks translated for its exit, so that the
 * next run with the same exit need not translate them again. Every run
 * must still stop exactly at its own exit and run through any other. A
 * block hook, or an instruction hook, makes every run translate. */
static const uint64_t Code = 0x1000, Other = 0x3000;
/* inc eax at Code, Code + 2, Code + 4 and Code + 6 */
static const uint8_t Incs[] = {0xff, 0xc0, 0xff, 0xc0, 0xff, 0xc0, 0xff, 0xc0};

static void on_block(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    (*(unsigned *)user_data)++;
}

static uc_engine *open_engine(bool insn_hook, unsigned *blocks)
{
    uc_engine *UC = NULL;
    uc_hook Hook;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &UC));
    OK(uc_mem_map(UC, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(UC, Other, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(UC, Code, Incs, sizeof(Incs)));
    if (insn_hook) {
        OK(uc_hook_add(UC, &Hook, UC_HOOK_INSN, on_block, blocks, 1, 0,
                       UC_X86_INS_SYSCALL));
    } else {
        OK(uc_hook_add(UC, &Hook, UC_HOOK_BLOCK, on_block, blocks, 1, 0));
    }
    return UC;
}

/* Runs from Begin to Until and checks EAX and RIP afterwards. */
static void run(uc_engine *UC, uint64_t Begin, uint64_t Until, uint32_t Eax)
{
    uint32_t Got = 0;
    uint64_t Rip = 0;

    OK(uc_emu_start(UC, Begin, Until, 0, 0));
    OK(uc_reg_read(UC, UC_X86_REG_EAX, &Got));
    OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
    TEST_CHECK(Got == Eax && Rip == Until);
    TEST_MSG("run %llx to %llx: eax %u, expected %u; rip %llx",
             (unsigned long long)Begin, (unsigned long long)Until, Got, Eax,
             (unsigned long long)Rip);
}

static void exits_move(bool insn_hook)
{
    unsigned Blocks = 0;
    uc_engine *UC = open_engine(insn_hook, &Blocks);

    run(UC, Code, Code + 4, 2);
    run(UC, Code, Code + 4, 4);
    /* Through the last exit, and to an exit inside the old blocks. */
    run(UC, Code, Code + 8, 8);
    run(UC, Code, Code + 6, 11);
    run(UC, Code, Code + 6, 14);
    /* From the last exit, then back to an earlier one. */
    run(UC, Code + 6, Code + 8, 15);
    run(UC, Code, Code + 4, 17);
    /* A run that starts at its exit runs nothing. */
    run(UC, Code + 4, Code + 4, 17);
    run(UC, Code, Code + 4, 19);
    if (!insn_hook) {
        TEST_CHECK(Blocks == 8);
        TEST_MSG("%u blocks", Blocks);
    }
    OK(uc_close(UC));
}

static void ExitsMoveWithBlockHook(void) { exits_move(false); }

static void ExitsMoveWithInsnHook(void) { exits_move(true); }

/* A cache request at the last exit gets the instructions there, not the
 * halt of the last run, which outside a run would end the block at once;
 * a run with that exit afterwards still stops at it. */
static void CacheRequestAtExit(void)
{
    unsigned Blocks = 0;
    uc_engine *UC = open_engine(false, &Blocks);
    uc_tb Tb;

    run(UC, Code, Code + 4, 2);
    OK(uc_ctl_request_cache(UC, Code + 4, &Tb));
    TEST_CHECK(Tb.pc == Code + 4 && Tb.icount >= 2 && Tb.size >= 4);
    TEST_MSG("block at %llx: %u instructions, %u bytes",
             (unsigned long long)Tb.pc, Tb.icount, Tb.size);
    OK(uc_ctl_request_cache(UC, Code, &Tb));
    TEST_CHECK(Tb.icount >= 4);
    run(UC, Code, Code + 4, 4);
    run(UC, Code, Code + 8, 8);
    OK(uc_close(UC));
}

/* New code at the same addresses runs, with the same exit. */
static void CodeChangesBetweenRuns(void)
{
    static const uint8_t Decs[] = {0xff, 0xc8, 0xff, 0xc8};
    unsigned Blocks = 0;
    uc_engine *UC = open_engine(false, &Blocks);

    run(UC, Code, Code + 4, 2);
    OK(uc_mem_write(UC, Code, Decs, sizeof(Decs)));
    run(UC, Code, Code + 4, 0);
    OK(uc_close(UC));
}

/* A nested run with its own exit, from a hook of the outer run. */
static void on_nested(uc_engine *uc, uint64_t address, uint32_t size,
                      void *user_data)
{
    unsigned *Calls = user_data;

    if (address == Code + 2 && !(*Calls)++) {
        /* Three incs at Other; the nested run stops after two. */
        OK(uc_emu_start(uc, Other, Other + 4, 0, 0));
    }
}

static void NestedRunWithOtherExit(void)
{
    unsigned Blocks = 0, Calls = 0;
    uc_engine *UC = open_engine(false, &Blocks);
    uc_hook Hook;

    OK(uc_mem_write(UC, Other, Incs, 6));
    run(UC, Code, Code + 4, 2);
    OK(uc_hook_add(UC, &Hook, UC_HOOK_CODE, on_nested, &Calls, Code + 2,
                   Code + 2));
    /* Two incs of the outer run and two of the nested one. */
    run(UC, Code, Code + 4, 6);
    run(UC, Code, Code + 4, 8);
    run(UC, Other, Other + 6, 11);
    run(UC, Code, Code + 8, 15);
    OK(uc_close(UC));
}

TEST_LIST = {{"ExitsMoveWithBlockHook", ExitsMoveWithBlockHook},
             {"ExitsMoveWithInsnHook", ExitsMoveWithInsnHook},
             {"CacheRequestAtExit", CacheRequestAtExit},
             {"CodeChangesBetweenRuns", CodeChangesBetweenRuns},
             {"NestedRunWithOtherExit", NestedRunWithOtherExit},
             {NULL, NULL}};
