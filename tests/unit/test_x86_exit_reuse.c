/* Original exit block reuse regression, NeverD contributors, 2026-12-21;
 * runs that end in turn at different addresses, 2026-12-24; an end behind
 * an absent page, 2026-12-25.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A top-level run keeps the blocks translated for its exit, so that the
 * next run with the same exit need not translate them again, and a block
 * with the halt of an exit in it outlives the runs that end elsewhere.
 * Every run must still stop exactly at its own exit and run through any
 * other. A block hook, or an instruction hook, makes every run translate,
 * and sees one block for a run that is one, whatever ran before. */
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

/* Two routines with an exit each, run in turn. Each run is one block to
 * a block hook, whichever run came before it, and no run stops at the
 * other's exit or misses its own. */
static void ExitsAlternate(void)
{
    unsigned Blocks = 0;
    uc_engine *UC = open_engine(false, &Blocks);
    uint32_t Eax = 0;

    OK(uc_mem_write(UC, Other, Incs, sizeof(Incs)));
    for (unsigned I = 0; I < 40; I++) {
        /* two, three and four incs at Code; one and four at Other */
        static const uint8_t Ends[] = {4, 2, 6, 8, 8, 4};
        const uint64_t Begin = I & 1 ? Other : Code;
        const unsigned End = Ends[I % 6];

        Eax += End / 2;
        run(UC, Begin, Begin + End, Eax);
        TEST_CHECK(Blocks == I + 1);
        TEST_MSG("%u blocks after %u runs", Blocks, I + 1);
    }
    OK(uc_close(UC));
}

/* A block that another block jumps to, and that a run ends in. The jump
 * stays linked when the next run ends further on: that run enters the
 * block with the first run's end in it, and has to go on through it. The
 * hook is called once for the block, not twice, and the block that jumps
 * runs once: a linked jump does not write the instruction pointer, and a
 * run that took it up again from there would count in EBX twice. */
static void ExitInLinkedBlock(void)
{
    /* inc ebx; jmp to Code + 0x20, where the incs are */
    static const uint8_t Jump[] = {0xff, 0xc3, 0xeb, 0x1c};
    const uint64_t Target = Code + 0x20;
    unsigned Blocks = 0;
    uc_engine *UC = open_engine(false, &Blocks);
    uint32_t Eax = 0, Ebx = 0;

    OK(uc_mem_write(UC, Code, Jump, sizeof(Jump)));
    OK(uc_mem_write(UC, Target, Incs, sizeof(Incs)));
    for (unsigned I = 0; I < 12; I++) {
        static const uint8_t Ends[] = {4, 4, 8, 4, 6, 8};
        const unsigned End = Ends[I % 6];

        Eax += End / 2;
        run(UC, Code, Target + End, Eax);
        OK(uc_reg_read(UC, UC_X86_REG_EBX, &Ebx));
        TEST_CHECK(Blocks == 2 * (I + 1) && Ebx == I + 1);
        TEST_MSG("%u blocks and ebx %u after %u runs", Blocks, Ebx, I + 1);
    }
    OK(uc_close(UC));
}

/* The same in real-mode code with a code segment that does not start at
 * zero: the ends of the runs are linear addresses. */
static void ExitsAlternateInRealMode(void)
{
    const uint16_t Cs = 0x0100;
    const uint64_t Base = (uint64_t)Cs << 4;
    unsigned Blocks = 0;
    uc_engine *UC = NULL;
    uc_hook Hook;
    uint16_t Ax = 0, Expected = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_16, &UC));
    OK(uc_mem_map(UC, Base, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(UC, Base, Incs, sizeof(Incs)));
    OK(uc_mem_write(UC, Base + 0x100, Incs, sizeof(Incs)));
    OK(uc_reg_write(UC, UC_X86_REG_CS, &Cs));
    OK(uc_hook_add(UC, &Hook, UC_HOOK_BLOCK, on_block, &Blocks, 1, 0));
    for (unsigned I = 0; I < 24; I++) {
        static const uint8_t Ends[] = {4, 2, 6, 8, 8, 4};
        const uint64_t Begin = Base + (I & 1 ? 0x100 : 0);
        const unsigned End = Ends[I % 6];

        Expected += End / 2;
        OK(uc_emu_start(UC, Begin, Begin + End, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_AX, &Ax));
        TEST_CHECK(Ax == Expected && Blocks == I + 1);
        TEST_MSG("run %u: ax %u for %u, %u blocks", I, Ax, Expected, Blocks);
    }
    OK(uc_close(UC));
}

/* Runs with a budget of instructions, which ends some of them before
 * their exit, between runs without one. */
static void ExitsAlternateWithBudgets(void)
{
    unsigned Blocks = 0;
    uc_engine *UC = open_engine(false, &Blocks);
    uint32_t Eax = 0, Got = 0;

    for (unsigned I = 0; I < 24; I++) {
        static const uint8_t Ends[] = {4, 8, 6, 8, 2, 4};
        static const uint8_t Budgets[] = {0, 3, 0, 1, 5, 0, 2};
        const unsigned End = Ends[I % 6], Budget = Budgets[I % 7];
        const unsigned Runs = Budget && Budget < End / 2 ? Budget : End / 2;

        Eax += Runs;
        OK(uc_emu_start(UC, Code, Code + End, 0, Budget));
        OK(uc_reg_read(UC, UC_X86_REG_EAX, &Got));
        TEST_CHECK(Got == Eax);
        TEST_MSG("run %u to %u with a budget of %u: eax %u for %u", I, End,
                 Budget, Got, Eax);
    }
    OK(uc_close(UC));
}

/* Several exits at once, set by uc_ctl and changed between runs. */
static void ExitsSetByCtl(void)
{
    unsigned Blocks = 0;
    uc_engine *UC = open_engine(false, &Blocks);
    uint32_t Eax = 0, Got = 0;
    uint64_t Rip = 0;

    OK(uc_ctl_exits_enable(UC));
    for (unsigned I = 0; I < 18; I++) {
        /* the first exit a run from Code meets, of one or two set */
        static const uint8_t Sets[][2] = {{4, 4}, {6, 6}, {4, 6},
                                          {8, 2}, {8, 8}, {6, 2}};
        uint64_t Exits[2] = {Code + Sets[I % 6][0], Code + Sets[I % 6][1]};
        const unsigned End = Sets[I % 6][0] < Sets[I % 6][1] ? Sets[I % 6][0]
                                                             : Sets[I % 6][1];

        OK(uc_ctl_set_exits(UC, Exits, 2));
        Eax += End / 2;
        OK(uc_emu_start(UC, Code, 0, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_EAX, &Got));
        OK(uc_reg_read(UC, UC_X86_REG_RIP, &Rip));
        TEST_CHECK(Got == Eax && Rip == Code + End);
        TEST_MSG("run %u: eax %u for %u, rip %llx", I, Got, Eax,
                 (unsigned long long)Rip);
    }
    OK(uc_close(UC));
}

static void on_interrupt(uc_engine *UC, uint32_t Number, void *user_data)
{
    (*(unsigned *)user_data)++;
    OK(uc_emu_stop(UC));
}

/* A run that ends at the first byte of a page, where the guest's page tables
 * have nothing in front of it. The guest touches nothing there, and gets no
 * page fault. */
static void ExitBehindAbsentPage(void)
{
    const uint64_t Page = 0x9000;
    /* inc eax; jmp Page */
    const uint8_t Back[] = {0xff, 0xc0, 0xeb, 0xec};
    uint32_t Table[1024] = {0};

    for (int ByCtl = 0; ByCtl < 2; ByCtl++) {
        uint32_t Directory = 0x2003, Cr0 = 0x80000011, Cr3 = 0x1000;
        uint32_t Eax = 0, Eip = 0, Cr2 = 0;
        unsigned Blocks = 0, Faults = 0;
        uint64_t Exit = Page;
        uc_engine *UC;
        uc_hook Hook;

        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &UC));
        OK(uc_mem_map(UC, 0, 0x10000, UC_PROT_ALL));
        for (uint32_t i = 0; i < 16; i++) {
            Table[i] = i == 8 ? 0 : i << 12 | 3;
        }
        OK(uc_mem_write(UC, Cr3, &Directory, sizeof(Directory)));
        OK(uc_mem_write(UC, 0x2000, Table, sizeof(Table)));
        OK(uc_mem_write(UC, Page + 16, Back, sizeof(Back)));
        OK(uc_reg_write(UC, UC_X86_REG_CR3, &Cr3));
        OK(uc_reg_write(UC, UC_X86_REG_CR0, &Cr0));
        OK(uc_reg_write(UC, UC_X86_REG_EAX, &Eax));
        OK(uc_hook_add(UC, &Hook, UC_HOOK_BLOCK, on_block, &Blocks, 1, 0));
        OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, on_interrupt, &Faults, 1, 0));
        if (ByCtl) {
            OK(uc_ctl_exits_enable(UC));
            OK(uc_ctl_set_exits(UC, &Exit, 1));
        }
        OK(uc_emu_start(UC, Page + 16, ByCtl ? 0 : Exit, 0, 0));
        OK(uc_reg_read(UC, UC_X86_REG_EAX, &Eax));
        OK(uc_reg_read(UC, UC_X86_REG_EIP, &Eip));
        OK(uc_reg_read(UC, UC_X86_REG_CR2, &Cr2));
        TEST_CHECK(Eax == 1 && Eip == Page && Blocks == 1);
        TEST_CHECK(Faults == 0 && Cr2 == 0);
        TEST_MSG("eax %u, eip %x, %u blocks, %u faults, cr2 %x", Eax, Eip,
                 Blocks, Faults, Cr2);
        OK(uc_close(UC));
    }
}

static void on_access(uc_engine *UC, uc_mem_type Type, uint64_t Address,
                      int Size, int64_t Value, void *user_data)
{
}

/* The end of a run is no code of the guest's, and the page tables need not
 * have it: the run is over when the PC gets there, whatever hooks it has. */
static void ExitOnAbsentPage(void)
{
    static const struct {
        const char *Name;
        uint8_t Code[5];
        size_t Size;
        uint32_t Begin;
    } Ways[] = {
        {"at the end of a page", {0xff, 0xc0}, 2, 0x7ffe},
        {"by a jump", {0xff, 0xc0, 0xeb, 0x0c}, 4, 0x7ff0},
        {"by a return", {0xff, 0xc0, 0xc3}, 3, 0x7f00},
    };
    static const struct {
        const char *Name;
        int Type;
        void *Callback;
    } Hooks[] = {
        {"no hook", 0, NULL},
        {"a code hook", UC_HOOK_CODE, on_block},
        {"a block hook", UC_HOOK_BLOCK, on_block},
        {"a hook for accesses", UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
         on_access},
    };
    const uint32_t Page = 0x8000, Directory = 0x2003, Cr3 = 0x1000;
    const uint32_t Cr0 = 0x80000011, Stack = 0x5000;
    uint32_t Table[1024] = {0};

    for (uint32_t I = 0; I < 16; I++) {
        Table[I] = I == 8 ? 0 : I << 12 | 3;
    }
    for (unsigned Case = 0; Case < 3 * 4 * 2 * 2; Case++) {
        const unsigned Way = Case % 3, Kind = Case / 3 % 4;
        const bool Counted = Case / 12 % 2, ByCtl = Case / 24;
        uint32_t Eax = 0, Eip = 0;
        unsigned Calls = 0, Faults = 0;
        uint64_t Exit = Page;
        uc_engine *UC;
        uc_hook Hook;
        uc_err Err;

        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &UC));
        OK(uc_mem_map(UC, 0, 0x10000, UC_PROT_ALL));
        OK(uc_mem_write(UC, Cr3, &Directory, sizeof(Directory)));
        OK(uc_mem_write(UC, 0x2000, Table, sizeof(Table)));
        OK(uc_mem_write(UC, Ways[Way].Begin, Ways[Way].Code, Ways[Way].Size));
        OK(uc_mem_write(UC, Stack, &Page, sizeof(Page)));
        OK(uc_reg_write(UC, UC_X86_REG_ESP, &Stack));
        OK(uc_reg_write(UC, UC_X86_REG_CR3, &Cr3));
        OK(uc_reg_write(UC, UC_X86_REG_CR0, &Cr0));
        OK(uc_reg_write(UC, UC_X86_REG_EAX, &Eax));
        OK(uc_hook_add(UC, &Hook, UC_HOOK_INTR, on_interrupt, &Faults, 1, 0));
        if (Hooks[Kind].Type) {
            OK(uc_hook_add(UC, &Hook, Hooks[Kind].Type, Hooks[Kind].Callback,
                           &Calls, 1, 0));
        }
        if (ByCtl) {
            OK(uc_ctl_exits_enable(UC));
            OK(uc_ctl_set_exits(UC, &Exit, 1));
        }
        Err = uc_emu_start(UC, Ways[Way].Begin, ByCtl ? 0 : Exit, 0,
                           Counted ? 100 : 0);
        OK(uc_reg_read(UC, UC_X86_REG_EAX, &Eax));
        OK(uc_reg_read(UC, UC_X86_REG_EIP, &Eip));
        TEST_CHECK(Err == UC_ERR_OK && Eax == 1 && Eip == Page && Faults == 0);
        TEST_MSG("%s, %s%s%s: error %d, eax %u, eip %x, %u faults",
                 Ways[Way].Name, Hooks[Kind].Name, Counted ? ", counted" : "",
                 ByCtl ? ", an exit set by uc_ctl" : "", Err, Eax, Eip, Faults);
        OK(uc_close(UC));
    }
}

TEST_LIST = {{"ExitsMoveWithBlockHook", ExitsMoveWithBlockHook},
             {"ExitsMoveWithInsnHook", ExitsMoveWithInsnHook},
             {"CacheRequestAtExit", CacheRequestAtExit},
             {"CodeChangesBetweenRuns", CodeChangesBetweenRuns},
             {"NestedRunWithOtherExit", NestedRunWithOtherExit},
             {"ExitsAlternate", ExitsAlternate},
             {"ExitInLinkedBlock", ExitInLinkedBlock},
             {"ExitsAlternateInRealMode", ExitsAlternateInRealMode},
             {"ExitsAlternateWithBudgets", ExitsAlternateWithBudgets},
             {"ExitsSetByCtl", ExitsSetByCtl},
             {"ExitBehindAbsentPage", ExitBehindAbsentPage},
             {"ExitOnAbsentPage", ExitOnAbsentPage},
             {NULL, NULL}};
