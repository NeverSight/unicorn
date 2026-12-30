/* Original tests of runs that a callback starts, NeverD contributors,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
#include "run_targets.h"

/* A callback may start a run of its own, to call a routine of the guest as a
 * rule. The run around the callback then goes on as if nothing had happened:
 * with its count, its time, its stop, its errors and its place in the code. */
enum {
    Outer = 0x4000, /* code of the outer run, at the end of a page */
    Inner = 0x8000, /* and of the nested ones: a 16-bit CPU reaches both */
    Region = 0x4000,
    Pages = 0x10000, /* unmapped */
    At = 3,          /* the instruction whose callback starts the run */
    MaxTold = 64,
};

static struct {
    const struct run_target *t;
    int depth;
    /* what the callback does */
    size_t count;
    uint64_t timeout;
    unsigned length; /* instructions of the nested run, without a count */
    uint64_t begin;
    unsigned stop_nested_at; /* the nested instruction to stop at, or 0 */
    bool stop_before, stop_after, write_pc, flush;
    uint64_t new_pc;
    void (*instead)(uc_engine *uc);
    /* what it finds */
    uc_err err;
    uint64_t pc;
    unsigned told; /* instructions of the outer run */
    uint64_t addresses[MaxTold];
    unsigned nested_told;
    size_t timed_out;
} n;

static uint64_t outer_pc(unsigned instruction)
{
    return Outer + (uint64_t)instruction * n.t->size;
}

static uint64_t inner_pc(unsigned instruction)
{
    return Inner + (uint64_t)instruction * n.t->size;
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    if (n.depth) {
        if (++n.nested_told == n.stop_nested_at) {
            OK(uc_emu_stop(uc));
        }
        return;
    }
    if (n.told < MaxTold) {
        n.addresses[n.told] = address;
    }
    if (n.told++ != At) {
        return;
    }
    n.depth = 1;
    if (n.stop_before) {
        OK(uc_emu_stop(uc));
    }
    if (n.instead) {
        n.instead(uc);
    } else {
        n.err =
            uc_emu_start(uc, n.begin | (uint64_t)n.t->isa_bit,
                         n.begin + n.length * n.t->size, n.timeout, n.count);
        n.pc = run_target_read(uc, n.t->pc);
        OK(uc_query(uc, UC_QUERY_TIMEOUT, &n.timed_out));
    }
    if (n.write_pc) {
        run_target_write(uc, n.t->pc, n.new_pc | (uint64_t)n.t->isa_bit);
    }
    if (n.stop_after) {
        OK(uc_emu_stop(uc));
    }
    n.depth = 0;
}

static uc_engine *open_target(const struct run_target *t)
{
    uc_engine *uc;
    uc_hook hook;

    memset(&n, 0, sizeof(n));
    n.t = t;
    n.begin = Inner;
    n.length = 10;
    OK(uc_open(t->arch, t->mode, &uc));
    /* A size that is set when there is a buffer comes too late. */
    OK(uc_ctl_set_tcg_buffer_size(uc, 1024 * 1024));
    OK(uc_mem_map(uc, Outer, 2 * Region, UC_PROT_ALL));
    run_target_fill(t, uc, Outer, 32);
    run_target_fill(t, uc, Inner, 32);
    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
    return uc;
}

/* Runs LENGTH instructions of the outer code, or COUNT of them. */
static uc_err run_outer(uc_engine *uc, unsigned length, uint64_t timeout,
                        size_t count)
{
    return uc_emu_start(uc, Outer | (uint64_t)n.t->isa_bit, outer_pc(length),
                        timeout, count);
}

/* The register has counted ADDED instructions, and the outer run has executed
 * and reported its first TOLD ones, each once. */
static void check_outer(uc_engine *uc, unsigned told, unsigned added,
                        const char *what)
{
    const uint32_t value = (uint32_t)run_target_read(uc, n.t->reg);
    const uint64_t pc = run_target_read(uc, n.t->pc);
    bool in_order = n.told == told && told <= MaxTold;

    for (unsigned i = 0; in_order && i < told; i++) {
        in_order = n.addresses[i] == outer_pc(i);
    }
    TEST_CHECK(value == added && in_order);
    TEST_MSG("%s, %s: register %u, not %u; %u instructions told, not %u; "
             "PC %llx",
             n.t->name, what, value, added, n.told, told,
             (unsigned long long)pc);
}

static void check_pc(uint64_t pc, uint64_t expected, const char *what)
{
    TEST_CHECK(pc == expected);
    TEST_MSG("%s, %s: PC %llx, not %llx", n.t->name, what,
             (unsigned long long)pc, (unsigned long long)expected);
}

/* Each run has a count of its own, or none. */
static void test_nested_counts(void)
{
    static const size_t counts[][2] = {
        {0, 0}, {15, 0}, {0, 5}, {15, 5}, {15, 1}};

    FOREACH_RUN_TARGET(t)
    {
        for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
            const unsigned outer = counts[i][0] ? counts[i][0] : 20;
            const unsigned inner = counts[i][1] ? counts[i][1] : 10;
            uc_engine *uc = open_target(t);

            n.count = counts[i][1];
            OK(run_outer(uc, 20, 0, counts[i][0]));
            OK(n.err);
            check_outer(uc, outer, outer + inner, "counts");
            check_pc(run_target_read(uc, t->pc), outer_pc(outer), "outer");
            check_pc(n.pc, inner_pc(inner), "nested");
            OK(uc_close(uc));
        }
    }
}

/* A stop ends the run it is asked for in, and no other. */
static void test_nested_stop(void)
{
    FOREACH_RUN_TARGET(t)
    {
        for (int counted = 0; counted < 2; counted++) {
            uc_engine *uc = open_target(t);

            n.stop_nested_at = 3;
            OK(run_outer(uc, 20, 0, counted ? 15 : 0));
            OK(n.err);
            check_pc(n.pc, inner_pc(2), "stopped nested run");
            check_outer(uc, counted ? 15 : 20, (counted ? 15 : 20) + 2,
                        "behind a stopped run");
            OK(uc_close(uc));

            for (int after = 0; after < 2; after++) {
                uc = open_target(t);
                n.stop_before = !after;
                n.stop_after = after;
                OK(run_outer(uc, 20, 0, counted ? 15 : 0));
                OK(n.err);
                check_pc(n.pc, inner_pc(10), "nested run");
                check_outer(uc, At + 1, At + 10, "stopped around a run");
                check_pc(run_target_read(uc, t->pc), outer_pc(At),
                         after ? "stop behind a run" : "stop before a run");
                OK(uc_close(uc));
            }
        }
    }
}

/* A PC that the callback writes behind the nested run is the outer run's. It
 * also is if the CPU is there already. */
static void test_nested_new_pc(void)
{
    FOREACH_RUN_TARGET(t)
    {
        for (int at_end = 0; at_end < 2; at_end++) {
            uc_engine *uc = open_target(t);
            uint32_t value;

            n.write_pc = true;
            n.new_pc = at_end ? inner_pc(10) : outer_pc(12);
            OK(uc_emu_start(uc, Outer | (uint64_t)t->isa_bit,
                            at_end ? inner_pc(16) : outer_pc(20), 0, 0));
            OK(n.err);
            value = (uint32_t)run_target_read(uc, t->reg);
            TEST_CHECK(value == At + 10u + (at_end ? 6 : 8));
            TEST_MSG("%s, new PC %s: register %u", t->name,
                     at_end ? "where the nested run ended" : "elsewhere",
                     value);
            OK(uc_close(uc));
        }
    }
}

/* The error of a nested run is that of its uc_emu_start alone. */
static void test_nested_error(void)
{
    FOREACH_RUN_TARGET(t)
    {
        uc_engine *uc = open_target(t);

        /* the last instruction of the mapped pages, then none */
        n.begin = Inner + Region - t->size;
        run_target_fill(t, uc, n.begin, 1);
        OK(run_outer(uc, 20, 0, 0));
        TEST_CHECK(n.err != UC_ERR_OK);
        check_pc(n.pc, Inner + Region, "error of a nested run");
        check_outer(uc, 20, 21, "behind an error");
        OK(uc_close(uc));
    }
}

/* The time of the outer run also is that of a nested run without one, and
 * a nested run that uses up its own time leaves the outer run alone. */
static void test_nested_timeout(void)
{
    FOREACH_RUN_TARGET(t)
    {
        uc_engine *uc = open_target(t);
        size_t timed_out = 0;

        n.begin = Inner + 0x1000;
        OK(uc_mem_write(uc, n.begin, t->loop, t->loop_size));
        /* A host that is busy with other things can let the time pass before
         * the nested run begins. */
        for (uint64_t limit = 20000; n.told <= At && limit < 10000000;
             limit *= 4) {
            run_target_write(uc, t->reg, 0);
            n.told = 0;
            OK(run_outer(uc, 20, limit, 0));
        }
        OK(n.err);
        TEST_CHECK(n.timed_out == 1);
        check_outer(uc, At + 1, At, "out of time in a nested run");
        check_pc(run_target_read(uc, t->pc), outer_pc(At), "out of time");
        OK(uc_query(uc, UC_QUERY_TIMEOUT, &timed_out));
        TEST_CHECK(timed_out == 1);
        OK(uc_close(uc));

        uc = open_target(t);
        n.begin = Inner + 0x1000;
        n.timeout = 1000;
        OK(uc_mem_write(uc, n.begin, t->loop, t->loop_size));
        OK(run_outer(uc, 20, 0, 0));
        OK(n.err);
        TEST_CHECK(n.timed_out == 1);
        TEST_MSG("%s: the nested run did not run out of time", t->name);
        check_outer(uc, 20, 20, "behind a timeout");
        OK(uc_query(uc, UC_QUERY_TIMEOUT, &timed_out));
        TEST_CHECK(timed_out == 0);
        OK(uc_close(uc));
    }
}

/* Runs that translate more than the code buffer holds, while the block of the
 * outer run waits in it for its callback. */
static void many_runs(uc_engine *uc)
{
    const unsigned blocks = 0x3000 / n.t->size;

    for (unsigned i = 0; i < 6000; i++) {
        const uint64_t begin = Inner + 0x1000 + (i % blocks) * n.t->size;
        const unsigned length = 1 + i / blocks;

        if (begin + length * n.t->size > Inner + Region) {
            continue;
        }
        n.err = uc_emu_start(uc, begin | (uint64_t)n.t->isa_bit,
                             begin + length * n.t->size, 0, 0);
        if (n.err != UC_ERR_OK) {
            break;
        }
    }
}

/* The same from a run that a callback started. */
static void many_runs_deeper(uc_engine *uc)
{
    many_runs(uc);
}

static void on_deeper(uc_engine *uc, uint64_t address, uint32_t size,
                      void *user_data)
{
    unsigned *calls = user_data;

    if (n.depth && !(*calls)++) {
        many_runs(uc);
    }
}

static void test_nested_code_buffer(void)
{
    FOREACH_RUN_TARGET(t)
    {
        for (int deeper = 0; deeper < 2; deeper++) {
            uc_engine *uc;
            uc_hook hook;
            unsigned calls = 0;
            uint32_t value, again;

            uc = open_target(t);
            run_target_fill(t, uc, Inner + 0x1000, 0x3000 / t->size);
            if (deeper) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_deeper, &calls,
                               inner_pc(1), inner_pc(1)));
            } else {
                n.instead = many_runs_deeper;
            }
            OK(run_outer(uc, 20, 0, 0));
            /* A run can give up what it has made itself. If the ones before it
             * have filled the buffer, it ends with an error of its own. */
            TEST_CHECK(n.err == UC_ERR_OK || n.err == UC_ERR_NOMEM);
            TEST_CHECK(n.told == 20);
            TEST_MSG("%s, %d: %u instructions told", t->name, deeper, n.told);
            /* The blocks that were there before still are right. */
            value = (uint32_t)run_target_read(uc, t->reg);
            n.told = At + 1;
            OK(run_outer(uc, 20, 0, 0));
            again = (uint32_t)run_target_read(uc, t->reg);
            TEST_CHECK(again - value == 20);
            TEST_MSG("%s: %u instructions", t->name, again - value);
            OK(uc_close(uc));
        }
    }
}

/* The first block of the outer code goes on to a second one, which the run of
 * the callback has made. That run then drops the first block, and translates
 * more than the buffer holds: the second one is given up, and others are where
 * it was. */
enum { Row = 1000, Passes = 16, Device = 0x20000 };

static uint64_t second;
static unsigned passes;

static void on_second(uc_engine *uc, uint64_t address, uint32_t size,
                      void *user_data)
{
    if (n.depth) {
        OK(uc_ctl_remove_cache(uc, Outer, second));
        run_target_write(uc, n.t->pc, Inner | (uint64_t)n.t->isa_bit);
    }
}

/* At the last instruction of the nested run's own code. */
static void on_last(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    if (n.depth && ++passes < Passes) {
        OK(uc_ctl_remove_cache(uc, Inner, Inner + Region));
        run_target_write(uc, n.t->pc, Inner | (uint64_t)n.t->isa_bit);
    } else {
        OK(uc_emu_stop(uc));
    }
}

static void run_and_drop(uc_engine *uc)
{
    const uint64_t value = run_target_read(uc, n.t->reg);

    OK(uc_ctl_remove_cache(uc, second, second + 1));
    n.err = run_outer(uc, Row, 0, 0);
    run_target_write(uc, n.t->reg, value);
}

static void test_dropped_block_goes_on(void)
{
    FOREACH_RUN_TARGET(t)
    {
        const unsigned last = Region / t->size - 1;
        uc_engine *uc = open_target(t);
        uc_hook hook;
        uc_tb block;
        uint64_t pc;
        uint32_t value;

        /* With a device, x86 code is translated from the first run on. */
        OK(uc_mmio_map(uc, Device, Region, NULL, NULL, NULL, NULL));
        run_target_fill(t, uc, Outer, Row);
        run_target_fill(t, uc, Inner, last + 1);
        OK(uc_ctl_request_cache(uc, Outer | t->isa_bit, &block));
        TEST_CHECK(block.size > At * t->size && block.size < Row * t->size);
        second = Outer + block.size;
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_second, NULL, second,
                       second));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_last, NULL, inner_pc(last),
                       inner_pc(last)));
        for (int run = 0; run < 4; run++) {
            /* The first two only make the blocks. */
            n.instead = run_and_drop;
            n.told = run < 2 ? At + 1 : 0;
            passes = 0;
            run_target_write(uc, t->reg, 0);
            OK(run_outer(uc, Row, 0, 0));
            value = (uint32_t)run_target_read(uc, t->reg);
            pc = run_target_read(uc, t->pc);
            if (run < 2) {
                continue;
            }
            OK(n.err);
            TEST_CHECK(passes == Passes);
            TEST_CHECK(n.told == Row && value == Row && pc == outer_pc(Row));
            TEST_MSG("%s, run %d: %u instructions told, register %u, PC %llx",
                     t->name, run, n.told, value, (unsigned long long)pc);
        }
        OK(uc_close(uc));
    }
}

/* A callback that drops the translated code returns into its block. */
static void on_edge(uc_engine *uc, uc_tb *current, uc_tb *previous,
                    void *user_data)
{
}

static void flush(uc_engine *uc)
{
    OK(uc_ctl_flush_tb(uc));
    OK(uc_emu_start(uc, Inner | (uint64_t)n.t->isa_bit, inner_pc(10), 0, 0));
    OK(uc_ctl_flush_tb(uc));
}

static void test_flush_in_callback(void)
{
    FOREACH_RUN_TARGET(t)
    {
        for (int edges = 0; edges < 2; edges++) {
            uc_engine *uc = open_target(t);
            uc_hook hook;

            if (edges) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_EDGE_GENERATED, on_edge, NULL,
                               1, 0));
            }
            n.instead = flush;
            OK(run_outer(uc, 20, 0, 0));
            check_outer(uc, 20, 30, "flush in a callback");
            n.told = At + 1;
            OK(run_outer(uc, 20, 0, 0));
            TEST_CHECK((uint32_t)run_target_read(uc, t->reg) == 50);
            OK(uc_close(uc));
        }
    }
}

/* uc_ctl_request_cache returns to the callback, also with an error. */
static void request(uc_engine *uc)
{
    const uint64_t isa_bit = (uint64_t)n.t->isa_bit;
    uc_tb tb = {0};

    OK(uc_ctl_request_cache(uc, Inner | isa_bit, &tb));
    TEST_CHECK(tb.pc == Inner);
    TEST_MSG("%s: block at %llx", n.t->name, (unsigned long long)tb.pc);
    n.err = uc_ctl_request_cache(uc, Pages | isa_bit, &tb);
}

static void test_request_in_callback(void)
{
    FOREACH_RUN_TARGET(t)
    {
        uc_engine *uc = open_target(t);

        n.instead = request;
        OK(run_outer(uc, 20, 0, 0));
        TEST_CHECK(n.err != UC_ERR_OK);
        check_outer(uc, 20, 20, "requests in a callback");
        OK(uc_close(uc));
    }
}

/* The code of a page is missing. The callback maps it and runs a routine of
 * the guest, while the block that needs it is being translated. */
static bool on_fetch(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    unsigned *calls = user_data;

    if ((*calls)++) {
        return false;
    }
    OK(uc_mem_map(uc, Inner + Region, Region, UC_PROT_ALL));
    run_target_fill(n.t, uc, Inner + Region, 32);
    n.depth = 1;
    n.err =
        uc_emu_start(uc, Inner | (uint64_t)n.t->isa_bit, inner_pc(10), 0, 0);
    n.depth = 0;
    return true;
}

static void test_run_in_fetch_hook(void)
{
    FOREACH_RUN_TARGET(t)
    {
        for (int requested = 0; requested < 2; requested++) {
            const uint64_t begin = Inner + Region - 4 * t->size;
            const uint64_t isa_bit = (uint64_t)t->isa_bit;
            uc_engine *uc = open_target(t);
            unsigned calls = 0;
            uint32_t value;
            uc_hook hook;
            uc_tb tb;

            if (t->mode == UC_MODE_16) {
                OK(uc_close(uc)); /* the page is behind its 64 KB */
                continue;
            }
            n.told = At + 1;
            run_target_fill(t, uc, begin, 4);
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_UNMAPPED, on_fetch,
                           &calls, 1, 0));
            if (requested) {
                OK(uc_ctl_request_cache(uc, (Inner + Region) | isa_bit, &tb));
                run_target_write(uc, t->reg, 10);
            }
            OK(uc_emu_start(uc, begin | isa_bit, Inner + Region + 8 * t->size,
                            0, 0));
            OK(n.err);
            value = (uint32_t)run_target_read(uc, t->reg);
            TEST_CHECK(calls == 1 && value == 22);
            TEST_MSG("%s: %u calls, register %u", t->name, calls, value);
            OK(uc_close(uc));
        }
    }
}

/* Behind a nested run the engine may look up the page of the address that the
 * run was to end at. What the callback that maps it does then, a run or a new
 * PC, is nothing that the outer run has to leave for. */
static struct {
    bool writes_pc;
    unsigned calls;
} behind;

static bool on_tlb(uc_engine *uc, uint64_t address, uc_mem_type type,
                   uc_tlb_entry *result, void *user_data)
{
    const uint64_t begin = Inner | (uint64_t)n.t->isa_bit;

    result->paddr = address;
    result->perms = UC_PROT_ALL;
    if (address >= Inner + Region && n.nested_told == 2 && !behind.calls) {
        ++behind.calls;
        if (behind.writes_pc) {
            run_target_write(uc, n.t->pc, begin);
        } else {
            OK(uc_emu_start(uc, begin, inner_pc(4), 0, 0));
        }
    }
    return true;
}

static void on_nested_code(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user_data)
{
    if (n.nested_told == 1) {
        OK(uc_ctl_flush_tlb(uc));
    }
}

static void test_behind_nested_run(void)
{
    FOREACH_RUN_TARGET(t)
    {
        for (int variant = 0; variant < 4; variant++) {
            const bool stopped = variant & 1;
            uc_engine *uc = open_target(t);
            uc_hook hook;

            behind.writes_pc = variant & 2;
            behind.calls = 0;
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_tlb, NULL, 1, 0));
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_nested_code, NULL, Inner,
                           Inner + Region - 1));
            OK(uc_mem_map(uc, Inner + Region, Region, UC_PROT_ALL));
            n.length = (Region + 0x100) / t->size;
            n.count = stopped ? 0 : 2;
            n.stop_nested_at = stopped ? 2 : 0;
            OK(run_outer(uc, 20, 0, 0));
            OK(n.err);
            check_outer(uc, 20,
                        20 + (stopped ? 1 : 2) + (behind.writes_pc ? 0 : 4),
                        behind.writes_pc ? "a PC behind a nested run"
                                         : "a run behind a nested run");
            TEST_CHECK(behind.calls == 1);
            OK(uc_close(uc));
        }
    }
}

/* With a list of exits, which takes the place of the end that uc_emu_start is
 * given: it holds for a nested run too. A callback may change it, and the next
 * run ends at the new one. */
static void change_exits(uc_engine *uc)
{
    uint64_t exits[] = {outer_pc(12), inner_pc(10)};

    OK(uc_ctl_set_exits(uc, exits, 2));
}

static void test_exits_in_callback(void)
{
    FOREACH_RUN_TARGET(t)
    {
        uc_engine *uc = open_target(t);
        uint64_t exits[] = {outer_pc(20), inner_pc(10)};

        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, exits, 2));
        OK(run_outer(uc, 0, 0, 0));
        OK(n.err);
        check_pc(n.pc, inner_pc(10), "nested run with exits");
        check_outer(uc, 20, 30, "exits");

        /* The block that is under way may end where it was going to. */
        n.instead = change_exits;
        n.told = 0;
        OK(run_outer(uc, 0, 0, 0));
        n.instead = NULL;
        n.told = 0;
        run_target_write(uc, t->reg, 0);
        OK(run_outer(uc, 0, 0, 0));
        OK(n.err);
        check_outer(uc, 12, 22, "changed exits");
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_nested_counts", test_nested_counts},
    {"test_nested_stop", test_nested_stop},
    {"test_nested_new_pc", test_nested_new_pc},
    {"test_nested_error", test_nested_error},
    {"test_nested_timeout", test_nested_timeout},
    {"test_nested_code_buffer", test_nested_code_buffer},
    {"test_dropped_block_goes_on", test_dropped_block_goes_on},
    {"test_flush_in_callback", test_flush_in_callback},
    {"test_request_in_callback", test_request_in_callback},
    {"test_run_in_fetch_hook", test_run_in_fetch_hook},
    {"test_behind_nested_run", test_behind_nested_run},
    {"test_exits_in_callback", test_exits_in_callback},
    {NULL, NULL},
};
