/* Original tests of runs that end, begin and are interrupted at the delay slot
 * of a branch, or skip it, NeverD contributors, 2026-12-25. Licensed under the
 * same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* Whatever happens between a branch and its delay slot, the slot is executed
 * and the branch is taken.
 *
 * +0 the branch to +14; +4 its slot, which loads; +8, +c, +10 what the branch
 * skips; +14, +18 what it goes to. The branch is in the middle or at the end
 * of a page. */
enum {
    Code = 0x10000,
    Next = Code + 0x2000, /* also a page of SPARC64 */
    Slot = 4,
    Target = 0x14,
    End = 0x1c,
    Nest = 0x18000,
    Data = 0x40000,
    Size = 0x8000,
    Value = 0x5a,
    MaxRuns = 12,
};

struct branch {
    const char *name;
    uc_arch arch;
    int mode;
    bool taken;
    uint32_t code;
};

#define MIPS32 UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN
#define MIPS64 UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_BIG_ENDIAN
#define SPARC32 UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN
#define SPARC64 UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN

static const struct branch branches[] = {
    {"mips32 b", MIPS32, true, 0x10000004},
    {"mips32 bne", MIPS32, true, 0x15200004},
    {"mips32 beq, not taken", MIPS32, false, 0x11200004},
    {"mips32 bnel", MIPS32, true, 0x55200004},
    {"mips32 jr", MIPS32, true, 0x01800008},
    {"mips64 b", MIPS64, true, 0x10000004},
    {"mips64 jr", MIPS64, true, 0x01800008},
    {"sparc32 ba", SPARC32, true, 0x10800005},
    {"sparc32 bne", SPARC32, true, 0x12800005},
    {"sparc32 be, not taken", SPARC32, false, 0x02800005},
    {"sparc32 bne,a", SPARC32, true, 0x32800005},
    {"sparc64 ba", SPARC64, true, 0x10800005},
    {"sparc64 bne,a", SPARC64, true, 0x32800005},
};

/* What the program is made of. */
static const struct machine {
    int pc, base, target, loaded, skipped, behind, nested;
    uint32_t load, skip, count, nest;
    uint32_t trap, invalid; /* for UC_HOOK_INTR and UC_HOOK_INSN_INVALID */
} mips = {
    .pc = UC_MIPS_REG_PC,
    .base = UC_MIPS_REG_9,
    .target = UC_MIPS_REG_12,
    .loaded = UC_MIPS_REG_11,
    .skipped = UC_MIPS_REG_8,
    .behind = UC_MIPS_REG_10,
    .nested = UC_MIPS_REG_13,
    .load = 0x8d2b0000,  /* lw $11, 0($9) */
    .skip = 0x25080001,  /* addiu $8, $8, 1 */
    .count = 0x254a0001, /* addiu $10, $10, 1 */
    .nest = 0x25ad0001,  /* addiu $13, $13, 1 */
    .trap = 0x00000034,  /* teq $0, $0 */
}, sparc = {
    .pc = UC_SPARC_REG_PC,
    .base = UC_SPARC_REG_G2,
    .target = UC_SPARC_REG_G6,
    .loaded = UC_SPARC_REG_G4,
    .skipped = UC_SPARC_REG_G1,
    .behind = UC_SPARC_REG_G3,
    .nested = UC_SPARC_REG_G5,
    .load = 0xc8008000,    /* ld [%g2], %g4 */
    .skip = 0x82006001,    /* add %g1, 1, %g1 */
    .count = 0x8600e001,   /* add %g3, 1, %g3 */
    .nest = 0x8a016001,    /* add %g5, 1, %g5 */
    .trap = 0x88704000,    /* udiv %g1, %g0, %g4 */
    .invalid = 0x00000001, /* unimp 1 */
};

enum event {
    Nothing,
    /* A stop, asked for by the callback */
    StopInFirstCodeHook,
    StopInLastCodeHook,
    StopInBlockHook,
    StopInReadHook,
    StopInEdgeHook,
    StopInTlbHook,
    StopInFetchHook,
    /* A run that the slot's code hook starts, and what it writes then */
    NestedRun,
    NestedRunAndPc,
    PcWritten,
    NestedRunInReadHook,
};

static const char *const events[] = {
    "nothing",
    "stop in the first code hook",
    "stop in the last code hook",
    "stop in the block hook",
    "stop in the read hook",
    "stop in the edge hook",
    "stop in the TLB hook",
    "stop in the fetch hook",
    "nested run",
    "nested run, PC written back",
    "PC written",
    "nested run in the read hook",
};

/* A slot that raises an exception, until a hook has written the load there. */
static const struct failure {
    const char *name;
    bool stops, nests; /* what the hook does then */
    unsigned times;    /* the exceptions until it writes the load */
    size_t count;      /* the limit of each run */
    enum event event;  /* in front of the slot */
} failures[] = {
    {"stop at each exception", true, false, 3, 0, Nothing},
    {"stop at the exception", true, false, 1, 0, Nothing},
    {"exceptions, steps", false, false, 3, 1, Nothing},
    {"exception", false, false, 1, 0, Nothing},
    {"nested run at the exception", false, true, 1, 0, Nothing},
    {"exceptions, stop in the code hook", false, false, 2, 0,
     StopInFirstCodeHook},
};

static struct {
    const struct branch *branch;
    const struct machine *m;
    uint64_t begin;
    enum event event;
    bool happened;
    unsigned told[2]; /* the slot */
    const struct failure *failure;
    unsigned raised, most; /* exceptions, and those of one run */
} s;

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void happen(uc_engine *uc, enum event event)
{
    const uint64_t pc = s.begin + Slot;

    if (event != s.event || s.happened) {
        return;
    }
    s.happened = true;
    if (event == NestedRun || event == NestedRunAndPc ||
        event == NestedRunInReadHook) {
        OK(uc_emu_start(uc, Nest, Nest + 8, 0, 0));
    }
    if (event == NestedRunAndPc || event == PcWritten) {
        OK(uc_reg_write(uc, s.m->pc, &pc));
    }
    if (event >= StopInFirstCodeHook && event <= StopInFetchHook) {
        OK(uc_emu_stop(uc));
    }
}

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    const bool last = user_data == &s.told[1];

    if (at == s.begin + Slot) {
        ++*(unsigned *)user_data;
        happen(uc, last ? StopInLastCodeHook : StopInFirstCodeHook);
        if (!last) {
            happen(uc, NestedRun);
            happen(uc, NestedRunAndPc);
            happen(uc, PcWritten);
        }
    }
}

static void on_block(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    if (at == s.begin + Slot) {
        happen(uc, StopInBlockHook);
    }
}

static void on_read(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                    int64_t value, void *user_data)
{
    happen(uc, StopInReadHook);
    happen(uc, NestedRunInReadHook);
}

static void on_edge(uc_engine *uc, uc_tb *cur, uc_tb *prev, void *user_data)
{
    if (cur->pc == s.begin + Slot) {
        happen(uc, StopInEdgeHook);
    }
}

static void put(uc_engine *uc, uint64_t at, uint32_t code)
{
    const uint8_t bytes[] = {code >> 24, code >> 16, code >> 8, code};

    OK(uc_mem_write(uc, at, bytes, sizeof(bytes)));
}

static void on_exception(uc_engine *uc, uint32_t number, void *user_data)
{
    if (++s.raised == s.failure->times) {
        put(uc, s.begin + Slot, s.m->load);
    }
    if (s.failure->nests) {
        OK(uc_emu_start(uc, Nest, Nest + 8, 0, 0));
    }
    /* A run that has lost its way raises more of them. */
    if (s.failure->stops || s.raised > s.failure->times) {
        OK(uc_emu_stop(uc));
    }
}

static bool on_invalid(uc_engine *uc, void *user_data)
{
    on_exception(uc, 0, user_data);
    return true;
}

static bool on_tlb(uc_engine *uc, uint64_t at, uc_mem_type type,
                   uc_tlb_entry *result, void *user_data)
{
    result->paddr = at;
    result->perms = UC_PROT_ALL;
    if (type == UC_MEM_FETCH && at == Next) {
        happen(uc, StopInTlbHook);
    }
    return true;
}

static uint32_t instruction(unsigned at)
{
    return at == 0          ? s.branch->code
           : at == Slot     ? s.m->load
           : at < Target    ? s.m->skip
                            : s.m->count;
}

static bool on_fetch(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                     int64_t value, void *user_data)
{
    OK(uc_mem_map(uc, Next, Size, UC_PROT_ALL));
    for (unsigned i = Slot; i < End; i += 4) {
        put(uc, s.begin + i, instruction(i));
    }
    happen(uc, StopInFetchHook);
    return true;
}

/* The program, whose branch is in front of the page end by BEFORE
 * instructions. */
static uc_engine *machine(const struct branch *branch, unsigned before,
                          enum event event, unsigned hooks)
{
    const uint64_t begin = Next - 4 * before, target = begin + Target,
                   data = Data;
    uc_engine *uc;
    uc_hook hook;

    memset(&s, 0, sizeof(s));
    s.branch = branch;
    s.m = branch->arch == UC_ARCH_MIPS ? &mips : &sparc;
    s.begin = begin;
    s.event = event;
    OK(uc_open(branch->arch, branch->mode, &uc));
    if (event == StopInTlbHook) {
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_tlb, NULL, 1, 0));
    }
    if (event == StopInFetchHook) {
        OK(uc_mem_map(uc, Code, Next - Code, UC_PROT_ALL));
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_UNMAPPED, on_fetch, NULL,
                       1, 0));
        put(uc, begin, branch->code);
    } else {
        OK(uc_mem_map(uc, Code, Nest + Size - Code, UC_PROT_ALL));
        for (unsigned i = 0; i < End; i += 4) {
            put(uc, begin + i, instruction(i));
        }
        put(uc, Nest, s.m->nest);
        put(uc, Nest + 4, s.m->nest);
    }
    OK(uc_reg_write(uc, s.m->base, &data));
    OK(uc_reg_write(uc, s.m->target, &target));
    for (unsigned i = 0; i < hooks; i++) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code,
                       &s.told[hooks == 1 ? event == StopInLastCodeHook : i], 1,
                       0));
    }
    if (event == StopInBlockHook) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_block, NULL, 1, 0));
    }
    if (event == StopInEdgeHook) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_EDGE_GENERATED, on_edge, NULL, 1, 0));
    }
    if (event == StopInReadHook || event == NestedRunInReadHook) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, on_read, NULL, 1, 0));
    }
    return uc;
}

static void map_data(uc_engine *uc)
{
    OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
    put(uc, Data, Value);
}

/* Goes on until the program's end, in runs of COUNT instructions. */
static unsigned finish(uc_engine *uc, uint64_t pc, size_t count)
{
    unsigned runs = 0;

    while (pc != s.begin + End && runs < MaxRuns) {
        const unsigned raised = s.raised;

        OK(uc_emu_start(uc, pc, s.begin + End, 0, count));
        pc = read_reg(uc, s.m->pc);
        runs++;
        if (s.raised - raised > s.most) {
            s.most = s.raised - raised;
        }
    }
    return runs;
}

static void check_end(uc_engine *uc, const char *what, unsigned n,
                      unsigned before, unsigned hooks)
{
    const uint64_t pc = read_reg(uc, s.m->pc);
    const uint64_t loaded = read_reg(uc, s.m->loaded);
    const uint64_t skipped = read_reg(uc, s.m->skipped);
    const uint64_t behind = read_reg(uc, s.m->behind);

    TEST_CHECK(pc == s.begin + End && loaded == Value && behind == 2 &&
               skipped == (s.branch->taken ? 0 : 3));
    TEST_MSG("%s, %u in front of a page end, %u code hooks, %s %u: PC +%x, "
             "loaded %x, %u skipped, %u behind",
             s.branch->name, before, hooks, what, n, (unsigned)(pc - s.begin),
             (unsigned)loaded, (unsigned)skipped, (unsigned)behind);
}

#define FOREACH_BRANCH(b, before, hooks)                                       \
    for (const struct branch *b = branches;                                    \
         b < branches + sizeof(branches) / sizeof(branches[0]); b++)           \
        if (!uc_arch_supported(b->arch)) {                                     \
            continue;                                                          \
        } else                                                                 \
            for (unsigned before = 0; before < 9; before++)                    \
                for (unsigned hooks = 0; hooks < 3; hooks++)

/* Runs of few instructions get to the same end as one run. */
static void test_delay_slot_steps(void)
{
    FOREACH_BRANCH (b, before, hooks) {
        for (unsigned step = 1; step < 5; step++) {
            uc_engine *uc = machine(b, before, Nothing, hooks);

            map_data(uc);
            finish(uc, s.begin, step);
            check_end(uc, "steps of", step, before, hooks);
            TEST_CHECK((hooks < 1 || s.told[0] == 1) &&
                       (hooks < 2 || s.told[1] == 1));
            TEST_MSG("%s, %u in front of a page end, steps of %u: the slot is "
                     "told %u and %u times",
                     b->name, before, step, s.told[0], s.told[1]);
            OK(uc_close(uc));
        }
    }
}

/* A run ends at an address in the program, and another one goes on there. */
static void test_delay_slot_until(void)
{
    FOREACH_BRANCH (b, before, hooks) {
        for (unsigned until = 4; until < End; until += 4) {
            uc_engine *uc = machine(b, before, Nothing, hooks);

            if (b->taken && until > Slot && until < Target) {
                OK(uc_close(uc));
                continue; /* never reached */
            }
            map_data(uc);
            OK(uc_emu_start(uc, s.begin, s.begin + until, 0, 0));
            finish(uc, read_reg(uc, s.m->pc), 0);
            check_end(uc, "until +", until, before, hooks);
            OK(uc_close(uc));
        }
    }
}

/* The slot's access fails and is repeated. */
static void test_delay_slot_fault(void)
{
    FOREACH_BRANCH (b, before, hooks) {
        for (unsigned count = 0; count < 2; count++) {
            uc_engine *uc = machine(b, before, Nothing, hooks);

            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(uc, s.begin, s.begin + End, 0,
                                       count ? 100 : 0));
            map_data(uc);
            finish(uc, read_reg(uc, s.m->pc), 0);
            check_end(uc, "fault, limited run", count, before, hooks);
            OK(uc_close(uc));
        }
    }
}

/* The slot raises an exception. A stop or a limit ends the run there: none
 * waits for an instruction that may raise it again. */
static void test_delay_slot_exceptions(void)
{
    const size_t kinds = sizeof(failures) / sizeof(failures[0]);

    FOREACH_BRANCH (b, before, hooks) {
        for (size_t i = 0; i < 2 * kinds; i++) {
            const struct failure *f = &failures[i / 2];
            const bool invalid = i % 2;
            uc_engine *uc = machine(b, before, f->event, hooks);
            uc_hook hook;

            /* A stop in front of the slot waits for a branch only. */
            if ((invalid && !s.m->invalid) ||
                (f->event && (!hooks || !b->taken))) {
                OK(uc_close(uc));
                continue;
            }
            s.failure = f;
            map_data(uc);
            put(uc, s.begin + Slot, invalid ? s.m->invalid : s.m->trap);
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_exception, NULL, 1, 0));
            OK(uc_hook_add(uc, &hook, UC_HOOK_INSN_INVALID, on_invalid, NULL, 1,
                           0));
            finish(uc, s.begin, f->count);
            check_end(uc, f->name, i % 2, before, hooks);
            TEST_CHECK(s.raised == f->times && s.most == 1 &&
                       (hooks < 1 || s.told[0] == f->times + 1) &&
                       (hooks < 2 || s.told[1] == f->times + 1));
            TEST_MSG("%s, %u in front of a page end, %u code hooks, %s: %u "
                     "exceptions, %u in one run, the slot is told %u and %u "
                     "times",
                     b->name, before, hooks, f->name, s.raised, s.most,
                     s.told[0], s.told[1]);
            if (f->nests) {
                const uint64_t nested = read_reg(uc, s.m->nested);

                TEST_CHECK(nested == 2);
                TEST_MSG("%s, %s: %u instructions of the nested run", b->name,
                         f->name, (unsigned)nested);
            }
            OK(uc_close(uc));
        }
    }
}

static void check_events(enum event first, enum event last)
{
    FOREACH_BRANCH (b, before, hooks) {
        for (enum event event = first; event <= last; event++) {
            /* A new PC is where hooks are told of the instruction again. */
            const bool again = event == NestedRunAndPc || event == PcWritten;
            uc_engine *uc;
            unsigned runs;

            if ((event == StopInFetchHook || event == StopInTlbHook) &&
                before != 1) {
                continue;
            }
            uc = machine(b, before, event, hooks);
            map_data(uc);
            runs = finish(uc, s.begin, 0);
            check_end(uc, events[event], runs, before, hooks);
            /* Each hook is told of the slot, and in no run twice. */
            for (unsigned i = 0; i < hooks; i++) {
                const unsigned told =
                    s.told[hooks == 1 ? event == StopInLastCodeHook : i];

                TEST_CHECK(told >= 1 && told <= runs + again);
                TEST_MSG("%s, %u in front of a page end, %u code hooks, %s: "
                         "hook %u is told %u times of the slot in %u runs",
                         b->name, before, hooks, events[event], i, told, runs);
            }
            if (s.happened && event >= NestedRun && event != PcWritten) {
                const uint64_t nested = read_reg(uc, s.m->nested);

                TEST_CHECK(nested == 2);
                TEST_MSG("%s, %s: %u instructions of the nested run", b->name,
                         events[event], (unsigned)nested);
            }
            OK(uc_close(uc));
        }
    }
}

static void test_delay_slot_stops(void)
{
    check_events(StopInFirstCodeHook, StopInFetchHook);
}

static void test_delay_slot_nested_runs(void)
{
    check_events(NestedRun, NestedRunInReadHook);
}

/* Branches that skip their slot when they are not taken, and are not. */
static const struct branch skipping[] = {
    {"mips32 beql", MIPS32, false, 0x51200004},
    {"mips32 bltzl", MIPS32, false, 0x05220004},
    {"mips64 beql", MIPS64, false, 0x51200004},
    {"sparc32 be,a", SPARC32, false, 0x22800005},
    {"sparc64 be,a", SPARC64, false, 0x22800005},
};

struct told {
    unsigned count;
    uint64_t at[8];
};

static void on_told(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    struct told *told = user_data;

    if (told->count < 8) {
        told->at[told->count] = at - s.begin;
    }
    told->count++;
}

/* The CPU does not execute the instruction in a slot that is skipped: no hook
 * is told of it, and a run that counts goes past it. */
static void test_delay_slot_skipped(void)
{
    static const uint64_t executed[] = {0, 8, 0xc, 0x10, 0x14, 0x18, End};
    enum { Insns = sizeof(executed) / sizeof(executed[0]) - 1 };

    for (unsigned i = 0; i < sizeof(skipping) / sizeof(skipping[0]); i++) {
        const struct branch *branch = &skipping[i];

        if (!uc_arch_supported(branch->arch)) {
            continue;
        }
        /* The slot follows in the same page, or begins the next one. */
        for (unsigned before = 1; before < 5; before += 3) {
            struct told told = {0};
            uc_engine *uc = machine(branch, before, Nothing, 0);
            uc_hook hook;
            uint64_t pc;

            TEST_CASE(branch->name);
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_told, &told, 1, 0));
            OK(uc_emu_start(uc, s.begin, s.begin + End, 0, 0));
            TEST_CHECK(told.count == Insns &&
                       !memcmp(told.at, executed, sizeof(told.at[0]) * Insns));
            TEST_MSG("before %u: told of %u, the second at +%x", before,
                     told.count, (unsigned)told.at[1]);
            OK(uc_hook_del(uc, hook));
            for (unsigned count = 1; count <= Insns; count++) {
                OK(uc_emu_start(uc, s.begin, s.begin + End, 0, count));
                pc = read_reg(uc, s.m->pc) - s.begin;
                TEST_CHECK(pc == executed[count]);
                TEST_MSG("before %u, count %u: ends at +%x, not +%x", before,
                         count, (unsigned)pc, (unsigned)executed[count]);
            }
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_delay_slot_steps", test_delay_slot_steps},
             {"test_delay_slot_until", test_delay_slot_until},
             {"test_delay_slot_fault", test_delay_slot_fault},
             {"test_delay_slot_exceptions", test_delay_slot_exceptions},
             {"test_delay_slot_stops", test_delay_slot_stops},
             {"test_delay_slot_nested_runs", test_delay_slot_nested_runs},
             {"test_delay_slot_skipped", test_delay_slot_skipped},
             {NULL, NULL}};
