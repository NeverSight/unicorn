/* Original tests of the block that a cache request gives, NeverD contributors,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
#include "run_targets.h"

/* uc_ctl_request_cache gives the block that a run would begin with at the
 * address. What is pending at the instruction that the CPU is at does not go
 * there: the branch of a delay slot, the rest of an IT block, the target of
 * an EXECUTE. */
enum { Code = 0x4000, Asked = 0x8000, Data = 0xb000, End = 0xc000 };
enum { Count = 20, Size = End - Code };

/* Next to mips32, whose code it shares an engine with: addiu $2, 1; b . */
static const struct run_target mips16 = {
    "mips16", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN,
    UC_MIPS_REG_2, UC_MIPS_REG_PC, 1, 2, "\x4a\x01", 2, "\x17\xff"};

static uint8_t memory[Size]; /* of the guest */

static struct {
    uint64_t address, kept;
    unsigned at; /* the callback to ask in */
    unsigned calls, blocks;
    uint64_t size; /* of the first block */
    uc_tb tb, kept_tb;
} c;

static void on_block(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    if (c.blocks++ == 0) {
        c.size = size;
    }
}

static void ask(uc_engine *uc)
{
    if (c.calls++ == c.at) {
        OK(uc_ctl_request_cache(uc, c.address, &c.tb));
        OK(uc_ctl_request_cache(uc, c.kept, &c.kept_tb));
    }
}

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    ask(uc);
}

static void on_read(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                    int64_t value, void *user_data)
{
    ask(uc);
}

static void on_edge(uc_engine *uc, uc_tb *cur, uc_tb *prev, void *user_data)
{
    ask(uc);
}

/* Code up to the end of the memory, where a run fails behind it. Its end is not
 * at the block, which it would drop. */
static uint64_t last_block(const struct run_target *t)
{
    return End - Count * t->size;
}

/* An engine with the code that is asked for. */
static uc_engine *machine(const struct run_target *t)
{
    uc_engine *uc;

    OK(uc_open(t->arch, t->mode, &uc));
    memset(memory, 0, sizeof(memory));
    OK(uc_mem_map_ptr(uc, Code, Size, UC_PROT_ALL, memory));
    run_target_fill(t, uc, last_block(t), Count);
    run_target_fill(t, uc, Asked, Count);
    OK(uc_mem_write(uc, Asked + Count * t->size, t->loop, t->loop_size));
    return uc;
}

/* The size of the first block of a run. It may fail behind that block: Thumb
 * code taken for ARM code does. */
static uint64_t first_block(const struct run_target *t, uint64_t address)
{
    uc_engine *uc = machine(t);
    uc_hook hook;

    memset(&c, 0, sizeof(c));
    OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_block, NULL, 1, 0));
    (void)uc_emu_start(uc, address, 0, 0, 2 * Count);
    OK(uc_close(uc));
    return c.size;
}

static void check(const char *name, const char *when, const uc_tb *tb,
                  uint64_t size)
{
    TEST_CHECK(tb->pc == Asked && tb->size == size);
    TEST_MSG("%s, %s: a block at %llx of %u bytes, not %u", name, when,
             (unsigned long long)tb->pc, tb->size, (unsigned)size);
}

/* A run begins with the block that the request gave, whose instructions are not
 * in memory any more. */
static void check_used(uc_engine *uc, const struct run_target *t,
                       const char *when)
{
    uint64_t added;

    memset(memory + last_block(t) - Code, 0, Count * t->size);
    run_target_write(uc, t->reg, 0);
    (void)uc_emu_start(uc, last_block(t) | t->isa_bit, 0, 0, 0);
    added = run_target_read(uc, t->reg);
    TEST_CHECK(added != 0 && added == c.kept_tb.icount);
    TEST_MSG("%s, %s: the run has a block of its own, %u and not %u", t->name,
             when, (unsigned)added, c.kept_tb.icount);
}

static void check_first_block(const struct run_target *t)
{
    for (int bit = 0; bit <= t->isa_bit; bit++) {
        /* A run at an address without bit 0 is one of ARM code. A request is
         * for the instruction set that the CPU is in. */
        const uint64_t fresh = first_block(t, Asked | bit);
        const uint64_t size = first_block(t, Asked | t->isa_bit);
        uc_engine *uc = machine(t);
        uc_hook hook;
        uc_tb tb;

        memset(&c, 0, sizeof(c));
        run_target_fill(t, uc, Code, Count);
        OK(uc_ctl_request_cache(uc, Asked | bit, &tb));
        check(t->name, "a new engine", &tb, fresh);
        OK(uc_emu_start(uc, Code | t->isa_bit, Code + Count * t->size, 0, 0));
        OK(uc_ctl_request_cache(uc, Asked | bit, &tb));
        check(t->name, "behind a run", &tb, size);
        OK(uc_ctl_remove_cache(uc, Code, Code + Size));
        OK(uc_ctl_request_cache(uc, Asked | bit, &tb));
        check(t->name, "behind a run, not cached", &tb, size);
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
        c.address = Asked | bit;
        c.kept = last_block(t) | bit;
        c.at = 3;
        OK(uc_ctl_flush_tb(uc));
        OK(uc_emu_start(uc, Code | t->isa_bit, Code + Count * t->size, 0, 0));
        check(t->name, "in a callback", &c.tb, size);
        check_used(uc, t, "in a callback");
        OK(uc_close(uc));
    }
}

static void test_cache_request_is_first_block(void)
{
    FOREACH_RUN_TARGET(t)
    {
        check_first_block(t);
    }
    if (uc_arch_supported(mips16.arch)) {
        check_first_block(&mips16);
    }
}

/* The callback is called at an instruction with something pending, which is
 * there behind the request. */
struct pending {
    const char *name;
    const char *target; /* in run_targets */
    unsigned at;        /* the callback */
    enum { CodeHook, ReadHook, EdgeHook } kind;
    int result;         /* a register, which has this value in the end */
    uint64_t expected;
    int base; /* points to memory */
    unsigned size;
    const char *code;
};

#define CODE(bytes) sizeof(bytes) - 1, bytes

static const struct pending pendings[] = {
    /* cmp r0, r0; itete eq; adds r1, #1; adds r1, #2; adds r1, #4;
     * adds r1, #8 */
    {"IT block", "thumb", 2, CodeHook, UC_ARM_REG_R1, 5, 0,
     CODE("\x80\x42\x0b\xbf\1\x31\2\x31\4\x31\x08\x31")},
    /* b +12; addiu $3, $3, 1; addiu $3, $3, 16 (skipped); addiu $3, $3, 2 */
    {"delay slot of a branch", "mips32", 1, CodeHook, UC_MIPS_REG_3, 3, 0,
     CODE("\x10\0\0\2\x24\x63\0\1\x24\x63\0\x10\x24\x63\0\2")},
    /* beq $3, $3, +12 and the same */
    {"delay slot of a condition", "mips32", 1, CodeHook, UC_MIPS_REG_3, 3, 0,
     CODE("\x10\x63\0\2\x24\x63\0\1\x24\x63\0\x10\x24\x63\0\2")},
    /* ba +12; add %o1, 1, %o1; add %o1, 16, %o1 (skipped); add %o1, 2, %o1 */
    {"delay slot of a branch", "sparc32", 1, CodeHook, UC_SPARC_REG_O1, 3, 0,
     CODE("\x10\x80\0\3\x92\2\x60\1\x92\2\x60\x10\x92\2\x60\2")},
    /* be +12 of a clear Z and the same: not taken */
    {"delay slot of a condition", "sparc32", 1, CodeHook, UC_SPARC_REG_O1, 19,
     0, CODE("\2\x80\0\3\x92\2\x60\1\x92\2\x60\x10\x92\2\x60\2")},
    /* exrl %r0, +10; ahi %r3, 0; l %r3, 0(%r4), which is executed twice. The
     * first edge is the one to the target of the EXECUTE. */
    {"access of an EXECUTE", "s390x", 0, ReadHook, UC_S390X_REG_R3, 0x5a, 1,
     CODE("\xc6\0\0\0\0\5\xa7\x3a\0\0\x58\x30\x40\0")},
    {"target of an EXECUTE", "s390x", 0, EdgeHook, UC_S390X_REG_R3, 0x5a, 1,
     CODE("\xc6\0\0\0\0\5\xa7\x3a\0\0\x58\x30\x40\0")},
};

static void test_cache_request_at_pending_state(void)
{
    for (size_t i = 0; i < sizeof(pendings) / sizeof(pendings[0]); i++) {
        const struct pending *p = &pendings[i];

        FOREACH_RUN_TARGET(t)
        {
            const uint64_t data = Data;
            uint64_t size, result = 0;
            uc_engine *uc;
            uc_hook hook;

            if (strcmp(t->name, p->target) != 0) {
                continue;
            }
            size = first_block(t, Asked | t->isa_bit);
            uc = machine(t);
            memset(&c, 0, sizeof(c));
            c.address = Asked | t->isa_bit;
            c.kept = last_block(t) | t->isa_bit;
            c.at = p->at;
            OK(uc_mem_write(uc, Code, p->code, p->size));
            OK(uc_mem_write(uc, Data, "\0\0\0\x5a", 4));
            if (p->base) {
                OK(uc_reg_write(uc, UC_S390X_REG_R4, &data));
            }
            if (p->kind == ReadHook) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, on_read, NULL, 1,
                               0));
            } else if (p->kind == EdgeHook) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_EDGE_GENERATED, on_edge,
                               NULL, 1, 0));
            } else {
                OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, 1, 0));
            }
            OK(uc_emu_start(uc, Code | t->isa_bit, Code + p->size, 0, 0));
            check(t->name, p->name, &c.tb, size);
            OK(uc_reg_read(uc, p->result, &result));
            TEST_CHECK(result == p->expected);
            TEST_MSG("%s, %s: the run goes on to %u, not %u", t->name, p->name,
                     (unsigned)result, (unsigned)p->expected);
            check_used(uc, t, p->name);
            OK(uc_close(uc));
        }
    }
}

/* The page of the code that is asked for needs a hook. What the hook asks for
 * is for the run whose callback has made the request. The request goes on. */
enum { WritesPC, Stops, TakesCode, Asks };

static const char *const asks[] = {"a new PC", "a stop",
                                   "the code of the run away"};

static struct {
    const struct run_target *t;
    int asks;
    bool armed, by_tlb;
    unsigned calls;
    uc_err err;
    uc_tb tb;
} r;

static void ask_run(uc_engine *uc)
{
    if (r.calls++) {
        return; /* for the entry that the hook of the fetch has dropped */
    }
    switch (r.asks) {
    case WritesPC:
        run_target_write(uc, r.t->pc, (Code + 0x800) | r.t->isa_bit);
        break;
    case Stops:
        OK(uc_emu_stop(uc));
        break;
    default:
        OK(uc_mem_protect(uc, Code, Asked - Code, UC_PROT_READ));
        break;
    }
}

static bool on_fetch(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                     int64_t value, void *user_data)
{
    if (at < Asked) {
        return false;
    }
    OK(uc_mem_protect(uc, Asked, End - Asked, UC_PROT_ALL));
    if (!r.by_tlb) {
        ask_run(uc);
    }
    return true;
}

static bool on_fill(uc_engine *uc, uint64_t at, uc_mem_type type,
                    uc_tlb_entry *result, void *user_data)
{
    result->paddr = at;
    result->perms = UC_PROT_ALL;
    if (r.armed && r.by_tlb && at >= Asked) {
        ask_run(uc);
    }
    return true;
}

static void on_request(uc_engine *uc, uint64_t at, uint32_t size,
                       void *user_data)
{
    if (r.armed) {
        r.err = uc_ctl_request_cache(uc, Asked | r.t->isa_bit, &r.tb);
        r.armed = false;
    }
}

/* A run that goes on past its code ends. */
static void on_loop(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    OK(uc_emu_stop(uc));
}

static void test_hook_of_request_asks_run(void)
{
    enum { At = 5 };

    FOREACH_RUN_TARGET(t)
    {
        for (int variant = 0; variant < Asks * 2 * 2; variant++) {
            const uint64_t end = Code + 0x800 + Count * t->size;
            const uint64_t at = Code + At * t->size;
            const uint64_t loop = Code + Count * t->size;
            const int warm = variant / Asks / 2 * 100;
            uint64_t value, pc;
            uc_engine *uc;
            uc_hook hook;
            uc_err err;

            memset(&r, 0, sizeof(r));
            r.t = t;
            r.asks = variant % Asks;
            r.by_tlb = variant / Asks % 2;
            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Code, Asked - Code, UC_PROT_ALL));
            OK(uc_mem_map(uc, Asked, End - Asked, UC_PROT_READ));
            if (r.by_tlb) {
                OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            }
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, NULL, 1, 0));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_fetch, NULL,
                           1, 0));
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_request, NULL, at, at));
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_loop, NULL, loop, loop));
            run_target_fill(t, uc, Code, Count);
            OK(uc_mem_write(uc, loop, t->loop, t->loop_size));
            run_target_fill(t, uc, Code + 0x800, Count);
            run_target_fill(t, uc, Asked, Count);
            OK(uc_mem_write(uc, Asked + Count * t->size, t->loop,
                            t->loop_size));
            for (int i = 0; i < warm; i++) {
                OK(uc_emu_start(uc, Code | t->isa_bit, end, 0, Count));
            }
            r.armed = true;
            run_target_write(uc, t->reg, 0);
            err = uc_emu_start(uc, Code | t->isa_bit, end, 0, 0);
            value = run_target_read(uc, t->reg);
            pc = run_target_read(uc, t->pc);
            TEST_CHECK(!r.err && r.calls && r.tb.pc == Asked);
            TEST_MSG("%s, a %s that asks for %s: the request gives %s, a "
                     "block at %llx, with %u calls",
                     t->name, r.by_tlb ? "TLB fill" : "fetch", asks[r.asks],
                     uc_strerror(r.err), (unsigned long long)r.tb.pc, r.calls);
            if (r.asks == WritesPC) {
                TEST_CHECK(!err && value == At + Count && pc == end);
            } else {
                TEST_CHECK(err == (r.asks == Stops ? UC_ERR_OK
                                                   : UC_ERR_FETCH_PROT) &&
                           value == At && pc == at);
            }
            TEST_MSG("%s, a %s that asks for %s%s: %s, register %u, PC %llx",
                     t->name, r.by_tlb ? "TLB fill" : "fetch", asks[r.asks],
                     warm ? ", after other runs" : "", uc_strerror(err),
                     (unsigned)value, (unsigned long long)pc);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {
    {"test_cache_request_is_first_block", test_cache_request_is_first_block},
    {"test_hook_of_request_asks_run", test_hook_of_request_asks_run},
    {"test_cache_request_at_pending_state",
     test_cache_request_at_pending_state},
    {NULL, NULL}};
