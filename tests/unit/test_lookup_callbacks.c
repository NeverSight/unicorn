/* Modified by NeverD contributors, 2026-12-30:
 * use the target width for addresses. */
/* Original tests of callbacks at the look-up of the next block, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "run_targets.h"

/* A run that comes to another page asks for it, by a UC_HOOK_TLB_FILL, before
 * it enters the block there. A PC that the callback writes is where the run
 * goes on, whatever the engine knows of the block: that the run is to end at
 * it, that an earlier run has ended inside it, or how long it is. */
enum {
    Code = 0x4000,
    From = 0x7000, /* of a branch to Next */
    Next = 0x8000, /* the first byte of a page */
    Elsewhere = 0x9000,
    Far = 0xc000, /* from Next, for any page size */
    Size = 0x8000,
    Before = 4, /* instructions in front of the branch */
    After = 6,  /* and at the new PC */
    Block = 10, /* at Next, where the known block ends */
    Last = 20,  /* at Next, where a hook stops the run */
};

/* Branches over 0x1000 bytes, with their delay slots. */
static const struct branch {
    uc_arch arch;
    int mode;
    unsigned size;
    const char *code;
    unsigned count; /* of instructions */
} branches[] = {
    {UC_ARCH_X86, UC_MODE_16, 3, "\xe9\xfd\x0f", 1},
    {UC_ARCH_X86, UC_MODE_32, 5, "\xe9\xfb\x0f\0\0", 1},
    {UC_ARCH_X86, UC_MODE_64, 5, "\xe9\xfb\x0f\0\0", 1},
    {UC_ARCH_ARM64, UC_MODE_ARM, 4, "\x00\x04\x00\x14", 1},
    {UC_ARCH_ARM, UC_MODE_ARM, 4, "\xfe\x03\x00\xea", 1},
    {UC_ARCH_ARM, UC_MODE_THUMB, 4, "\x00\xf0\xfe\xbf", 1},
    {UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, 8,
     "\x10\x00\x03\xff\x00\x00\x00\x00", 2},
    {UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN, 8,
     "\xff\x03\x00\x10\x00\x00\x00\x00", 2},
    {UC_ARCH_RISCV, UC_MODE_RISCV32, 4, "\x6f\x10\x00\x00", 1},
    {UC_ARCH_RISCV, UC_MODE_RISCV64, 4, "\x6f\x10\x00\x00", 1},
    {UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, 4, "\x48\x00\x10\x00",
     1},
    {UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, 4, "\x48\x00\x10\x00",
     1},
    {UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, 8,
     "\x10\x80\x04\x00\x01\x00\x00\x00", 2},
    {UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, 8,
     "\x10\x80\x04\x00\x01\x00\x00\x00", 2},
    {UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, 4, "\xa7\xf4\x08\x00", 1},
    {UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, 4, "\x60\x00\x0f\xfe", 1},
    {UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, 4, "\x1d\x00\x00\x08", 1},
};

static const struct branch no_branch;

static const struct branch *branch_of(const struct run_target *t)
{
    for (size_t i = 0; i < sizeof(branches) / sizeof(branches[0]); i++) {
        if (branches[i].arch == t->arch && branches[i].mode == t->mode) {
            return &branches[i];
        }
    }
    TEST_ASSERT(false);
    return NULL;
}

enum { WritesPC, Stops, StopsAndWritesPC, Runs, Actions };

static const char *const actions[] = {"a new PC", "a stop",
                                      "a stop and a new PC", "a run"};

static struct {
    const struct run_target *t;
    int action;
    bool armed;
    unsigned calls;
} l;

static uint64_t pc_of(uint64_t begin, uint64_t instruction)
{
    return begin + instruction * l.t->size;
}

static bool on_fill(uc_engine *uc, uint64_t address, uc_mem_type type,
                    uc_tlb_entry *result, void *user_data)
{
    const uint64_t begin = Elsewhere | (uint64_t)l.t->isa_bit;

    result->paddr = address;
    result->perms = UC_PROT_ALL;
    if (!l.armed || address >= Elsewhere) {
        return true;
    }
    if (address < Next) {
        /* The engine may have asked for the page of the last run's end. */
        OK(uc_ctl_flush_tlb(uc));
        return true;
    }
    if (run_target_read(uc, l.t->pc) != Next) {
        return true;
    }
    l.armed = false;
    l.calls++;
    if (l.action == Stops || l.action == StopsAndWritesPC) {
        OK(uc_emu_stop(uc));
    }
    if (l.action == WritesPC || l.action == StopsAndWritesPC) {
        run_target_write(uc, l.t->pc, begin);
    }
    if (l.action == Runs) {
        OK(uc_emu_start(uc, begin, pc_of(Elsewhere, 2), 0, 0));
    }
    return true;
}

static void on_last(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    OK(uc_emu_stop(uc));
}

/* A run through Next, to the instruction UNTIL there, on an engine whose
 * earlier runs ended at the instruction EARLIER. */
static unsigned check(const struct branch *b, unsigned until, unsigned earlier,
                      bool counted, const char *what)
{
    const struct run_target *t = l.t;
    const uint64_t begin =
        (b->size ? From : Next) - (uint64_t)Before * t->size;
    const uint64_t isa_bit = (uint64_t)t->isa_bit;
    const size_t count = counted ? Before + b->count + After : 0;
    unsigned value, expected = Before + until;
    uint64_t pc, end;
    uc_engine *uc;
    uc_hook hook;

    if (counted && expected > Before + After) {
        expected = Before + After;
    }
    end = pc_of(Next, expected - Before);

    OK(uc_open(t->arch, t->mode, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, NULL, 1, 0));
    if (!counted) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_last, NULL,
                       pc_of(Elsewhere, After), pc_of(Elsewhere, After)));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_last, NULL,
                       pc_of(Next, Last), pc_of(Next, Last)));
    }
    run_target_fill(t, uc, begin, Before);
    if (b->size) {
        OK(uc_mem_write(uc, From, b->code, b->size));
    }
    run_target_fill(t, uc, Next, 32);
    run_target_fill(t, uc, Elsewhere, 32);

    l.armed = false;
    l.calls = 0;
    for (int i = 0; i < 100; i++) {
        OK(uc_emu_start(uc, begin | isa_bit, pc_of(Next, earlier), 0,
                        counted ? 1000 : 0));
    }
    OK(uc_ctl_flush_tlb(uc));
    run_target_write(uc, t->reg, 0);
    l.armed = true;
    OK(uc_emu_start(uc, begin | isa_bit,
                    until == Last ? Code + 0x800 : pc_of(Next, until), 0,
                    count));

    if (l.calls) {
        switch (l.action) {
        case WritesPC:
            expected = Before + After;
            end = pc_of(Elsewhere, After);
            break;
        case Stops:
            expected = Before;
            end = Next;
            break;
        case StopsAndWritesPC:
            expected = Before;
            end = Elsewhere;
            break;
        default:
            expected += 2;
            break;
        }
    }
    value = (unsigned)run_target_read(uc, t->reg);
    pc = run_target_read(uc, t->pc);
    TEST_CHECK(value == expected && pc == end);
    TEST_MSG("%s, %s%s, %s%s: %u calls, register %u, not %u, PC %llx, not %llx",
             t->name, what, counted ? " with a count" : "",
             b->size ? "by a branch, " : "", actions[l.action], l.calls, value,
             expected, (unsigned long long)pc, (unsigned long long)end);
    OK(uc_close(uc));
    return l.calls;
}

static void test_callback_at_lookup(void)
{
    FOREACH_RUN_TARGET(t)
    {
        l.t = t;
        for (l.action = 0; l.action < Actions; l.action++) {
            for (int variant = 0; variant < 4; variant++) {
                const struct branch *b =
                    variant & 1 ? branch_of(t) : &no_branch;
                const bool counted = variant & 2;
                unsigned calls = check(b, 0, 0, counted, "the run's end");

                calls += check(b, Last, Block, counted, "an earlier end");
                calls += check(b, Block, Block, counted, "a block");
                TEST_CHECK(calls >= 2);
                TEST_MSG("%s, %s: %u calls", t->name, actions[l.action],
                         calls);
            }
        }
    }
}

/* A page of code that is another one by the next run, after a flush of the
 * TLB: the block in front of it is known to go on in the old one. */
static bool on_mapped(uc_engine *uc, uint64_t address, uc_mem_type type,
                      uc_tlb_entry *result, void *user_data)
{
    const uint64_t *next = user_data;

    result->paddr = address >= Next ? address - Next + *next : address;
    result->perms = UC_PROT_ALL;
    return true;
}

static void test_another_page(void)
{
    enum { Other = Code + Size };

    FOREACH_RUN_TARGET(t)
    {
        for (int branch = 0; branch < 2; branch++) {
            const struct branch *b = branch ? branch_of(t) : &no_branch;
            const uint64_t begin =
                (b->size ? From : Next) - (uint64_t)Before * t->size;
            const uint64_t isa_bit = (uint64_t)t->isa_bit;
            uint64_t next = Next;
            uc_engine *uc;
            uc_hook hook;

            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
            OK(uc_mem_map(uc, Other, 0x4000, UC_PROT_ALL));
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_mapped, &next, 1,
                           0));
            run_target_fill(t, uc, begin, Before);
            if (b->size) {
                OK(uc_mem_write(uc, From, b->code, b->size));
            }
            run_target_fill(t, uc, Next, 32);
            OK(uc_mem_write(uc, Other, t->loop, t->loop_size));
            for (int i = 0; i < 102; i++) {
                const unsigned expected = i & 1 ? Before : Before + After;
                unsigned value;

                next = i & 1 ? Other : Next;
                OK(uc_ctl_flush_tlb(uc));
                run_target_write(uc, t->reg, 0);
                OK(uc_emu_start(uc, begin | isa_bit, 0, 0,
                                Before + b->count + After));
                value = (unsigned)run_target_read(uc, t->reg);
                TEST_CHECK(value == expected);
                TEST_MSG("%s%s, run %d: register %u, not %u", t->name,
                         branch ? ", by a branch" : "", i, value, expected);
                if (value != expected) {
                    break;
                }
            }
            OK(uc_close(uc));
        }
    }
}

/* The next page cannot be executed, and its hook of the TLB asks for something
 * before the engine finds that out. The fetch there is not made then, and
 * nobody is told of it. */
enum { Nothing, NewPC, Stop, Refuses, RefusesWithNewPC, Requests };

static const char *const requests[] = {
    "nothing", "a new PC", "a stop", "a refusal", "a refusal and a new PC",
};

static struct {
    int request;
    unsigned fetches;
} f;

static bool on_fill_first(uc_engine *uc, uint64_t address, uc_mem_type type,
                          uc_tlb_entry *result, void *user_data)
{
    const uint64_t begin = Far | (uint64_t)l.t->isa_bit;

    result->paddr = address;
    result->perms = UC_PROT_ALL;
    if (!l.armed || type != UC_MEM_FETCH || address < Next || address >= Far ||
        run_target_read(uc, l.t->pc) != Next) {
        return true;
    }
    l.armed = false;
    l.calls++;
    if (f.request == NewPC || f.request == RefusesWithNewPC) {
        run_target_write(uc, l.t->pc, begin);
    }
    if (f.request == Stop) {
        OK(uc_emu_stop(uc));
    }
    return f.request < Refuses;
}

static bool on_fetch(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    f.fetches++;
    OK(uc_mem_protect(uc, Next, Far - Next, UC_PROT_ALL));
    return true;
}

static void check_fetch(const struct branch *b, bool counted)
{
    const struct run_target *t = l.t;
    const uint64_t begin =
        (b->size ? From : Next) - (uint64_t)Before * t->size;
    const uint64_t isa_bit = (uint64_t)t->isa_bit;
    const size_t count = counted ? Before + b->count + After : 0;
    const unsigned fetches = f.request == Nothing;
    uint64_t pc, end = pc_of(Next, After);
    unsigned value, expected = Before + After;
    uc_err err, expected_err = UC_ERR_OK;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(t->arch, t->mode, &uc));
    OK(uc_mem_map(uc, Code, Next - Code, UC_PROT_ALL));
    OK(uc_mem_map(uc, Next, Far - Next, UC_PROT_READ));
    OK(uc_mem_map(uc, Far, 0x4000, UC_PROT_ALL));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill_first, NULL, 1, 0));
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_fetch, NULL, 1, 0));
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_last, NULL, pc_of(Far, After),
                   pc_of(Far, After)));
    run_target_fill(t, uc, begin, Before);
    if (b->size) {
        OK(uc_mem_write(uc, From, b->code, b->size));
    }
    run_target_fill(t, uc, Next, 32);
    run_target_fill(t, uc, Far, 32);

    l.calls = 0;
    f.fetches = 0;
    l.armed = true;
    run_target_write(uc, t->reg, 0);
    err = uc_emu_start(uc, begin | isa_bit, pc_of(Next, After), 0, count);
    switch (f.request) {
    case NewPC:
        end = pc_of(Far, After);
        break;
    case Nothing:
        break;
    default:
        expected = Before;
        end = f.request == RefusesWithNewPC ? Far : Next;
        expected_err = f.request == Stop ? UC_ERR_OK : UC_ERR_MMU_FETCH;
        break;
    }
    value = (unsigned)run_target_read(uc, t->reg);
    pc = run_target_read(uc, t->pc);
    TEST_CHECK(l.calls == 1 && f.fetches == fetches && err == expected_err &&
               value == expected && pc == end);
    TEST_MSG("%s%s%s, %s: %u calls, %u fetches, %s, register %u, not %u, PC "
             "%llx, not %llx",
             t->name, b->size ? ", by a branch" : "",
             counted ? ", with a count" : "", requests[f.request], l.calls,
             f.fetches, uc_strerror(err), value, expected,
             (unsigned long long)pc, (unsigned long long)end);
    if (!err && !f.fetches && pc == Next) {
        /* The next run makes the fetch. */
        OK(uc_emu_start(uc, Next | isa_bit, pc_of(Next, After), 0, 0));
        value = (unsigned)run_target_read(uc, t->reg);
        TEST_CHECK(f.fetches == 1 && value == Before + After);
        TEST_MSG("%s, resumed: %u fetches, register %u", t->name, f.fetches,
                 value);
    }
    OK(uc_close(uc));
}

static void test_no_fetch_behind_request(void)
{
    FOREACH_RUN_TARGET(t)
    {
        l.t = t;
        for (f.request = 0; f.request < Requests; f.request++) {
            for (int variant = 0; variant < 4; variant++) {
                check_fetch(variant & 1 ? branch_of(t) : &no_branch,
                            variant & 2);
            }
        }
    }
}

/* In front of a run the engine asks for the page of the run's end, to drop the
 * blocks that go on behind it. It does so whatever the callback asks for,
 * which is for the run: the run and the next one end where they are to. */
enum { StopsRun, KeepsPC, RunsCode, EndActions };

static const char *const end_actions[] = {"stops the run", "writes the same PC",
                                          "runs code"};

static bool on_fill_of_end(uc_engine *uc, uint64_t address, uc_mem_type type,
                           uc_tlb_entry *result, void *user_data)
{
    result->paddr = address;
    result->perms = UC_PROT_ALL;
    if (!l.armed || address != Next) {
        return true;
    }
    l.armed = false;
    l.calls++;
    switch (l.action) {
    case StopsRun:
        OK(uc_emu_stop(uc));
        break;
    case KeepsPC:
        run_target_write(uc, l.t->pc, Next | (uint64_t)l.t->isa_bit);
        break;
    default:
        OK(uc_emu_start(uc, Elsewhere | (uint64_t)l.t->isa_bit,
                        pc_of(Elsewhere, 2), 0, 0));
        break;
    }
    return true;
}

static void test_callback_at_the_end(void)
{
    FOREACH_RUN_TARGET(t)
    {
        const uint64_t begin = Next | (uint64_t)t->isa_bit;
        const uint64_t end = Next + (uint64_t)Block * t->size;

        l.t = t;
        for (l.action = 0; l.action < EndActions; l.action++) {
            uint64_t value, pc;
            unsigned expected = Block + (l.action == RunsCode ? 2 : 0);
            uc_engine *uc;
            uc_hook hook;

            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill_of_end, NULL, 1,
                           0));
            run_target_fill(t, uc, Next, 32);
            run_target_fill(t, uc, Elsewhere, 32);
            l.armed = false;
            l.calls = 0;
            /* The block at Next goes on behind the end of the next runs. The
             * end of these is on another page. */
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_last, NULL,
                           pc_of(Next, Last), pc_of(Next, Last)));
            for (int i = 0; i < 100; i++) {
                OK(uc_emu_start(uc, begin, Code + 0x800, 0, 0));
            }
            OK(uc_ctl_flush_tlb(uc));
            run_target_write(uc, t->reg, 0);
            l.armed = true;
            OK(uc_emu_start(uc, begin, end, 0, 0));
            pc = run_target_read(uc, t->pc);
            if (l.action == StopsRun && pc != end) {
                OK(uc_emu_start(uc, pc | (uint64_t)t->isa_bit, end, 0, 0));
                pc = run_target_read(uc, t->pc);
            }
            value = run_target_read(uc, t->reg);
            TEST_CHECK(l.calls == 1 && value == expected && pc == end);
            TEST_MSG("%s, the callback %s: %u calls, register %u, not %u, PC "
                     "%llx, not %llx",
                     t->name, end_actions[l.action], l.calls, (unsigned)value,
                     expected, (unsigned long long)pc,
                     (unsigned long long)end);
            OK(uc_close(uc));
        }
    }
}

/* A callback that refuses the page of an access ends the run in front of the
 * instruction, or at the PC it writes. */
static bool on_fill_of_data(uc_engine *uc, uint64_t address, uc_mem_type type,
                            uc_tlb_entry *result, void *user_data)
{
    result->paddr = address;
    result->perms = UC_PROT_ALL;
    if (address != Far) {
        return true;
    }
    l.calls++;
    if (l.action == WritesPC) {
        run_target_write(uc, l.t->pc, Elsewhere);
    }
    return false;
}

static void test_refused_access(void)
{
    static const struct {
        uc_arch arch;
        int mode, address;
        uc_err error;
        const char *insn; /* accesses the memory at the address */
    } accesses[] = {
        {UC_ARCH_X86, UC_MODE_64, UC_X86_REG_RSI, UC_ERR_MMU_READ,
         "\x8a\x0e\x90\x90"},
        {UC_ARCH_X86, UC_MODE_64, UC_X86_REG_RSI, UC_ERR_MMU_WRITE,
         "\x88\x0e\x90\x90"},
        {UC_ARCH_ARM64, UC_MODE_ARM, UC_ARM64_REG_X2, UC_ERR_MMU_READ,
         "\x41\x00\x40\x39"},
        {UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, UC_PPC_REG_5,
         UC_ERR_MMU_READ, "\x88\x85\x00\x00"},
        {UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, UC_S390X_REG_R4, UC_ERR_MMU_READ,
         "\x43\x30\x40\x00"},
    };
    const uint64_t data = Far, elsewhere = Elsewhere + 0x800;

    FOREACH_RUN_TARGET(t)
    {
        l.t = t;
        for (size_t i = 0;
             i < 2 * 2 * sizeof(accesses) / sizeof(accesses[0]); i++) {
            const size_t row = i / 4;
            const uint64_t access = pc_of(Next, Before);
            const bool warm = i & 1;
            uint64_t value, pc, expected;
            uc_engine *uc;
            uc_hook hook;
            uc_err err;

            if (accesses[row].arch != t->arch || accesses[row].mode != t->mode) {
                continue;
            }
            l.action = i & 2 ? WritesPC : Actions;
            expected = l.action == WritesPC ? Elsewhere : access;
            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
            OK(uc_mem_map(uc, Far, Size, UC_PROT_ALL));
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill_of_data, NULL,
                           1, 0));
            run_target_fill(t, uc, Next, Before);
            OK(uc_mem_write(uc, access, accesses[row].insn, 4));
            run_target_fill(t, uc, access + 4, After);
            run_target_write(uc, accesses[row].address, elsewhere);
            for (int k = 0; k < (warm ? 200 : 0); k++) {
                OK(uc_emu_start(uc, Next, access + 4 + After * t->size, 0, 0));
            }
            run_target_write(uc, accesses[row].address, data);
            run_target_write(uc, t->reg, 0);
            l.calls = 0;
            err = uc_emu_start(uc, Next, access + 4 + After * t->size, 0, 0);
            value = run_target_read(uc, t->reg);
            pc = run_target_read(uc, t->pc);
            TEST_CHECK(err == accesses[row].error && l.calls == 1 &&
                       value == Before && pc == expected);
            TEST_MSG("%s, a refused %s%s%s: %s, %u calls, register %u, not %u, "
                     "PC %llx, not %llx",
                     t->name,
                     accesses[row].error == UC_ERR_MMU_READ ? "read" : "write",
                     l.action == WritesPC ? " with a new PC" : "",
                     warm ? " after other runs" : "", uc_strerror(err), l.calls,
                     (unsigned)value, Before, (unsigned long long)pc,
                     (unsigned long long)expected);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {
    {"test_callback_at_lookup", test_callback_at_lookup},
    {"test_callback_at_the_end", test_callback_at_the_end},
    {"test_refused_access", test_refused_access},
    {"test_no_fetch_behind_request", test_no_fetch_behind_request},
    {"test_another_page", test_another_page},
    {NULL, NULL},
};
