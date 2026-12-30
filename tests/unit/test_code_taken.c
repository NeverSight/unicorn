/* Modified by NeverD contributors, 2026-12-30:
 * register widths and x86 call targets. */
/* Original tests of callbacks that take away the code that runs, NeverD
 * contributors, 2026-12-26. Licensed under the same terms as the Unicorn unit
 * tests. */
#define TEST_CASE_MAXSIZE 160
#include "run_targets.h"

/* A callback takes the page away that the next instruction is on, or the right
 * to execute it. The run ends in front of that instruction, unless a hook of
 * the fetch allows it: the instruction is executed then, and its hooks are
 * told of it once. */
enum {
    Code = 0x4000,
    Data = 0x8000,
    Nested = 0xc000,
    Size = 0x4000,
    Elsewhere = Nested + 0x400,
    Before = 5, /* instructions in front of the load */
    After = 6,
    Total = Before + 1 + After,
    Beyond = 3, /* that a run with a count does not come to */
    Warm = 100, /* runs: an engine can treat code that ran often in its own
                 * way */
};

/* Loads a byte from the address in the register, into another one. */
static const struct load {
    uc_arch arch;
    int mode, address;
    unsigned size;
    const char *code;
} loads[] = {
    {UC_ARCH_X86, UC_MODE_16, UC_X86_REG_ESI, 2, "\x8a\x0c"},
    {UC_ARCH_X86, UC_MODE_32, UC_X86_REG_ESI, 2, "\x8a\x0e"},
    {UC_ARCH_X86, UC_MODE_64, UC_X86_REG_RSI, 2, "\x8a\x0e"},
    {UC_ARCH_ARM64, UC_MODE_ARM, UC_ARM64_REG_X2, 4, "\x41\x00\x40\x39"},
    {UC_ARCH_ARM, UC_MODE_ARM, UC_ARM_REG_R2, 4, "\x00\x10\xd2\xe5"},
    {UC_ARCH_ARM, UC_MODE_THUMB, UC_ARM_REG_R2, 2, "\x11\x78"},
    {UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, UC_MIPS_REG_4, 4,
     "\x90\x83\x00\x00"},
    {UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN, UC_MIPS_REG_4, 4,
     "\x00\x00\x83\x90"},
    {UC_ARCH_RISCV, UC_MODE_RISCV32, UC_RISCV_REG_A2, 4, "\x83\x45\x06\x00"},
    {UC_ARCH_RISCV, UC_MODE_RISCV64, UC_RISCV_REG_A2, 4, "\x83\x45\x06\x00"},
    {UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, UC_PPC_REG_5, 4,
     "\x88\x85\x00\x00"},
    {UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, UC_PPC_REG_5, 4,
     "\x88\x85\x00\x00"},
    {UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, UC_SPARC_REG_O1, 4,
     "\xd4\x0a\x60\x00"},
    {UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, UC_SPARC_REG_O1, 4,
     "\xd4\x0a\x60\x00"},
    {UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, UC_S390X_REG_R4, 4, "\x43\x30\x40\x00"},
    {UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_M68K_REG_A0, 2, "\x12\x10"},
    {UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, UC_TRICORE_REG_A2, 2, "\x14\x21"},
};

static const struct load *load_of(const struct run_target *t)
{
    for (size_t i = 0; i < sizeof(loads) / sizeof(loads[0]); i++) {
        if (loads[i].arch == t->arch && loads[i].mode == t->mode) {
            return &loads[i];
        }
    }
    TEST_ASSERT(false);
    return NULL;
}

/* Which callback takes the code away. */
enum {
    OneCodeHook,
    CodeHooks, /* the first of two */
    ReadHook,
    FillHook, /* of the TLB, for the page of the data */
    BlockHook,
    BlockHooks, /* the first of two */
    InsnHook,   /* of an instruction in the place of the load */
    NestedRun,  /* the hook of a run that the hook of the load starts */
    ByCallbacks
};

static const char *const by[] = {
    "the code hook",
    "the first of two code hooks",
    "a memory hook",
    "a hook of the TLB",
    "a block hook",
    "the first of two block hooks",
    "the hook of the instruction before",
    "the hook of a run in a callback",
};

enum { Protects, Unmaps, Ways };

enum { Whole, Counted, Steps, Runs };

static const char *const runs[] = {"", ", with a count",
                                   ", one instruction at a time"};

enum {
    NotGivenBack,
    ByFetchHook,
    ByNewPC, /* that the hook of the fetch writes */
    BySameCallback,
    AnotherPage, /* is taken away: nothing happens */
    Ends
};

static const char *const what[] = {
    "",
    ", given back by the hook of the fetch",
    ", where the hook of the fetch goes on elsewhere",
    ", given back by the same callback",
    ", of another page",
};

/* CPUID and MRS, which the hook takes the place of. */
static const struct load hooked[] = {
    {UC_ARCH_X86, UC_MODE_16, UC_X86_INS_CPUID, 2, "\x0f\xa2"},
    {UC_ARCH_X86, UC_MODE_32, UC_X86_INS_CPUID, 2, "\x0f\xa2"},
    {UC_ARCH_X86, UC_MODE_64, UC_X86_INS_CPUID, 2, "\x0f\xa2"},
    {UC_ARCH_ARM64, UC_MODE_ARM, UC_ARM64_INS_MRS, 4, "\x01\x00\x38\xd5"},
};

static const struct load *hooked_of(const struct run_target *t)
{
    for (size_t i = 0; i < sizeof(hooked) / sizeof(hooked[0]); i++) {
        if (hooked[i].arch == t->arch && hooked[i].mode == t->mode) {
            return &hooked[i];
        }
    }
    return NULL;
}

static struct {
    const struct run_target *t;
    const struct load *load;
    int callback, way, end;
    bool armed;
    unsigned told;    /* of the instruction, to the last of its hooks */
    unsigned fetches; /* told to the hook */
    unsigned blocks;  /* told to a hook, but not with one of them all */
    uint64_t at;      /* of the instruction */
} c;

static void write_code(uc_engine *uc)
{
    const uint64_t at = Code + Before * c.t->size;

    run_target_fill(c.t, uc, Code, Before);
    OK(uc_mem_write(uc, at, c.load->code, c.load->size));
    run_target_fill(c.t, uc, at + c.load->size, After + Beyond);
}

static void give_back(uc_engine *uc)
{
    if (c.way == Protects) {
        OK(uc_mem_protect(uc, Code, Size, UC_PROT_ALL));
    } else {
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        write_code(uc);
    }
}

static void take(uc_engine *uc)
{
    const uint64_t page = c.end == AnotherPage ? Nested : Code;

    if (!c.armed) {
        return;
    }
    c.armed = false;
    if (c.way == Protects) {
        OK(uc_mem_protect(uc, page, Size, UC_PROT_READ));
    } else {
        OK(uc_mem_unmap(uc, page, Size));
    }
    if (c.end == BySameCallback) {
        give_back(uc);
    }
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    take(uc);
}

static void on_code_starts(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user_data)
{
    if (c.armed) {
        uint64_t reg = run_target_read(uc, c.t->reg);

        OK(uc_emu_start(uc, Nested | (uint64_t)c.t->isa_bit, Nested + c.t->size,
                        0, 0));
        run_target_write(uc, c.t->reg, reg);
    }
}

static void on_told(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    c.told++;
}

static void on_block(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    c.blocks++;
}

static void on_elsewhere(uc_engine *uc, uint64_t address, uint32_t size,
                         void *user_data)
{
    OK(uc_emu_stop(uc));
}

static void on_read(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                    int64_t value, void *user_data)
{
    take(uc);
}

static int on_cpuid(uc_engine *uc, void *user_data)
{
    take(uc);
    return 1;
}

static uint32_t on_mrs(uc_engine *uc, uc_arm64_reg reg,
                       const uc_arm64_cp_reg *cp_reg, void *user_data)
{
    take(uc);
    return 1;
}

static bool on_fill(uc_engine *uc, uint64_t address, uc_mem_type type,
                    uc_tlb_entry *result, void *user_data)
{
    result->paddr = address;
    result->perms = UC_PROT_ALL;
    if (address >= Data && address < Data + Size) {
        take(uc);
    }
    return true;
}

static bool on_fetch(uc_engine *uc, uc_mem_type type, uint64_t address,
                     int size, int64_t value, void *user_data)
{
    c.fetches++;
    TEST_CHECK(address == c.at);
    TEST_MSG("%s: a fetch at %llx, not %llx", c.t->name,
             (unsigned long long)address, (unsigned long long)c.at);
    if (c.end != ByFetchHook && c.end != ByNewPC) {
        return false;
    }
    give_back(uc);
    if (c.end == ByNewPC) {
        run_target_write(uc, c.t->pc, Elsewhere | (uint64_t)c.t->isa_bit);
    }
    return true;
}

static void add_hooks(uc_engine *uc)
{
    const uint64_t load = Code + Before * c.t->size;
    uc_hook hook;

    switch (c.callback) {
    case OneCodeHook:
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, load, load));
        break;
    case CodeHooks:
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, load, load));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_told, NULL, load, load));
        break;
    case ReadHook:
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, on_read, NULL, Data, Data));
        break;
    case FillHook:
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, NULL, 1, 0));
        break;
    case BlockHook:
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_code, NULL, Code, Code));
        break;
    case BlockHooks:
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_code, NULL, Code, Code));
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_told, NULL, Code, Code));
        break;
    case InsnHook:
        OK(uc_hook_add(uc, &hook, UC_HOOK_INSN,
                       c.t->arch == UC_ARCH_X86 ? (void *)on_cpuid
                                                : (void *)on_mrs,
                       NULL, 1, 0, c.load->address));
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_block, NULL, Code,
                       Code + Size - 1));
        break;
    default:
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code_starts, NULL, load,
                       load));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, Nested, Nested));
        break;
    }
    OK(uc_hook_add(uc, &hook,
                   UC_HOOK_MEM_FETCH_PROT | UC_HOOK_MEM_FETCH_UNMAPPED,
                   on_fetch, NULL, 1, 0));
}

/* From BEGIN to END or to an error, all at once or in steps. */
static uc_err run(uc_engine *uc, uint64_t begin, uint64_t end, int kind)
{
    const uint64_t isa_bit = (uint64_t)c.t->isa_bit;
    uc_err err = UC_ERR_OK;

    if (kind == Counted) {
        end += (uint64_t)Beyond * c.t->size;
        return uc_emu_start(uc, begin | isa_bit, end, 0, Total);
    }
    if (kind == Whole) {
        return uc_emu_start(uc, begin | isa_bit, end, 0, 0);
    }
    for (unsigned i = 0; i < Total && begin != end && !err; i++) {
        err = uc_emu_start(uc, begin | isa_bit, end, 0, 1);
        begin = run_target_read(uc, c.t->pc);
    }
    return err;
}

static void check(int kind, bool warm)
{
    const struct run_target *t = c.t;
    const uint64_t end = Code + (Before + After) * t->size + c.load->size;
    const bool refused = c.end == NotGivenBack;
    const bool redirected = c.end == ByNewPC;
    const bool at_block = c.callback == BlockHook || c.callback == BlockHooks;
    const bool two = c.callback == CodeHooks || c.callback == BlockHooks;
    const unsigned done = at_block ? 0 : Before;
    /* The run ends at the count, or where a hook stops it. */
    const unsigned elsewhere = kind == Whole ? After
                               : done        ? Total - done - 1
                                             : Total;
    const unsigned expected_value = refused      ? done
                                    : redirected ? done + elsewhere
                                                 : Before + After;
    const uc_err expected = !refused          ? UC_ERR_OK
                            : c.way == Unmaps ? UC_ERR_FETCH_UNMAPPED
                                              : UC_ERR_FETCH_PROT;
    const uint64_t stop = Elsewhere + After * t->size;
    uint64_t pc, value;
    uc_engine *uc;
    uc_hook hook;
    uc_err err;

    c.at = Code + done * t->size;
    if (c.callback == InsnHook) {
        c.at += c.load->size;
    }
    OK(uc_open(t->arch, t->mode, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, Nested, Size, UC_PROT_ALL));
    write_code(uc);
    run_target_fill(t, uc, Nested, 1);
    run_target_fill(t, uc, Elsewhere, Total);
    if (c.callback != InsnHook) {
        write_word(uc, c.load->address, Data, wide_words(t->arch, t->mode));
    }
    add_hooks(uc);
    if (kind == Whole) {
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_elsewhere, NULL, stop,
                       stop));
    }
    c.armed = false;
    for (int i = 0; warm && i < Warm; i++) {
        OK(run(uc, Code, end, kind));
    }
    if (c.callback == FillHook) {
        OK(uc_ctl_flush_tlb(uc));
    }
    c.armed = true;
    c.told = c.fetches = c.blocks = 0;
    run_target_write(uc, t->reg, 0);
    err = run(uc, Code, end, kind);
    TEST_CHECK(err == expected);
    TEST_MSG("ends with %s", uc_strerror(err));
    value = run_target_read(uc, t->reg);
    pc = run_target_read(uc, t->pc);
    TEST_CHECK(value == expected_value);
    TEST_MSG("the register is %llu, not %u", (unsigned long long)value,
             expected_value);
    TEST_CHECK(pc == (refused      ? c.at
                      : redirected ? Elsewhere + elsewhere * t->size
                                   : end));
    TEST_MSG("the PC is %llx", (unsigned long long)pc);
    TEST_CHECK(c.fetches ==
               (refused || redirected || c.end == ByFetchHook ? 1 : 0));
    TEST_MSG("the hook is told of %u fetches", c.fetches);
    TEST_CHECK(c.told == (two && !refused && !redirected ? 1 : 0));
    TEST_MSG("the second hook is called %u times", c.told);
    if (c.callback == InsnHook && kind != Steps) {
        TEST_CHECK(c.blocks == 1);
        TEST_MSG("the hook is told of %u blocks", c.blocks);
    }

    if (refused) {
        /* The instruction runs when its memory is there again. */
        give_back(uc);
        OK(run(uc, c.at, end, kind == Counted ? Whole : kind));
        value = run_target_read(uc, t->reg);
        TEST_CHECK(value == Before + After);
        TEST_MSG("the register is %llu after another run",
                 (unsigned long long)value);
    }
    OK(uc_close(uc));
}

static void test_by_each_callback(void)
{
    FOREACH_RUN_TARGET(t)
    {
        c.t = t;
        for (int i = 0; i < ByCallbacks * Ways * Ends * Runs * 2; i++) {
            const bool warm = i & 1;
            const int kind = i / 2 % Runs;
            const int rest = i / 2 / Runs;

            c.callback = rest % ByCallbacks;
            c.load = c.callback == InsnHook ? hooked_of(t) : load_of(t);
            if (!c.load) {
                continue; /* no hook takes the place of an instruction */
            }
            c.way = rest / ByCallbacks % Ways;
            c.end = rest / ByCallbacks / Ways;
            if (c.callback == NestedRun && c.end == AnotherPage) {
                continue; /* that would be the page of the nested run */
            }
            TEST_CASE_("%s: %s %s%s%s%s", t->name, by[c.callback],
                       c.way == Unmaps ? "unmaps the code"
                                       : "takes the right to execute",
                       what[c.end], runs[kind],
                       warm ? ", after other runs" : "");
            check(kind, warm);
        }
    }
}

/* The memory of a context that a callback restores has no page with the code
 * that runs. */
static void on_code_restores(uc_engine *uc, uint64_t address, uint32_t size,
                             void *user_data)
{
    if (c.armed) {
        c.armed = false;
        OK(uc_context_restore(uc, user_data));
    }
}

static void test_by_restored_memory(void)
{
    FOREACH_RUN_TARGET(t)
    {
        const uint64_t begin = Code | (uint64_t)t->isa_bit;
        const uint64_t end = Code + (Before + After) * t->size;
        uc_context *context;
        uint64_t value, pc;
        uc_engine *uc;
        uc_hook hook;
        uc_err err;

        c.t = t;
        c.at = Code + Before * t->size;
        for (int warm = 0; warm < 2; warm++) {
            TEST_CASE_("%s%s", t->name, warm ? ", after other runs" : "");
            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
            OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY));
            OK(uc_context_alloc(uc, &context));
            OK(uc_context_save(uc, context));
            OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
            run_target_fill(t, uc, Code, Before + After);
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code_restores, context,
                           c.at, c.at));
            c.armed = false;
            for (int i = 0; warm && i < Warm; i++) {
                OK(uc_emu_start(uc, begin, end, 0, 0));
            }
            c.armed = true;
            run_target_write(uc, t->reg, 0);
            err = uc_emu_start(uc, begin, end, 0, 0);
            value = run_target_read(uc, t->reg);
            pc = run_target_read(uc, t->pc);
            TEST_CHECK(err == UC_ERR_FETCH_UNMAPPED && value == Before &&
                       pc == c.at);
            TEST_MSG("%s, the register is %llu, the PC %llx", uc_strerror(err),
                     (unsigned long long)value, (unsigned long long)pc);
            OK(uc_context_free(context));
            OK(uc_close(uc));
        }
    }
}

/* The end of a run that has begun at Code and whose code is fetched again at
 * C.AT, where the register is DONE. MORE instructions add to it then. */
static void check_end(uc_engine *uc, uc_err err, uint64_t done, unsigned more)
{
    const bool refused = c.end == NotGivenBack;
    const uint64_t value = run_target_read(uc, c.t->reg);
    const uint64_t pc = run_target_read(uc, c.t->pc);
    const uint64_t from = c.end == ByNewPC ? Elsewhere : c.at;

    TEST_CHECK(err == (refused ? UC_ERR_FETCH_PROT : UC_ERR_OK) &&
               value == done + (refused ? 0 : more) &&
               pc == from + (refused ? 0 : more * c.t->size) && c.fetches == 1);
    TEST_MSG("%s, the register is %llu, the PC %llx, %u fetches",
             uc_strerror(err), (unsigned long long)value,
             (unsigned long long)pc, c.fetches);
}

static uc_engine *open_code(const struct run_target *t)
{
    uc_engine *uc;

    OK(uc_open(t->arch, t->mode, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Size, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, Nested, Size, UC_PROT_ALL));
    run_target_fill(t, uc, Elsewhere, Total);
    return uc;
}

/* Behind the store of its return address a call is completed. The code is
 * fetched again where the next block begins, of which nothing has been
 * counted. */
static void test_behind_a_call(void)
{
    enum { Target = Code + 0x100, Stack = Data + 0x800 };

    FOREACH_RUN_TARGET(t)
    {
        const uint32_t stack = Stack;
        const uint64_t target = LEINT64(Target);

        if (t->arch != UC_ARCH_X86) {
            continue;
        }
        c.t = t;
        c.way = Protects;
        for (int i = 0; i < (ByNewPC + 1) * 2; i++) {
            const bool warm = i & 1;
            const struct load *load = load_of(t);
            uc_engine *uc = open_code(t);
            uc_hook hook;
            uc_err err;

            c.end = i / 2;
            c.at = Target;
            TEST_CASE_("%s%s%s", t->name, what[c.end],
                       warm ? ", after other runs" : "");
            /* call *(%esi), or *(%si) */
            OK(uc_mem_write(
                uc, Code, t->mode == UC_MODE_16 ? "\xff\x14" : "\xff\x16", 2));
            run_target_fill(t, uc, Target, Total);
            OK(uc_mem_write(uc, Data, &target, t->mode)); /* 2, 4 or 8 */
            write_word(uc, load->address, Data, t->mode == UC_MODE_64);
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE_AFTER, on_read, NULL, 1,
                           0));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_fetch, NULL, 1,
                           0));
            c.armed = false;
            for (int j = warm ? Warm : 0; j >= 0; j--) {
                c.armed = !j;
                c.fetches = 0;
                run_target_write(uc, t->reg, 0);
                OK(uc_reg_write(uc, UC_X86_REG_ESP, &stack));
                err = uc_emu_start(uc, Code, 0, 0, Total);
            }
            check_end(uc, err, 0, Total - 1);
            OK(uc_close(uc));
        }
    }
}

/* The hook of a delay slot takes the code away. The branch is carried out,
 * and the code is fetched again at its target. */
static void test_in_delay_slot(void)
{
    enum { Target = Code + 0x10 };

    FOREACH_RUN_TARGET(t)
    {
        const uint64_t slot = Code + t->size;
        const char *branch;

        if (t->arch == UC_ARCH_SPARC) {
            branch = "\x10\x80\0\4";
        } else if (t->arch == UC_ARCH_MIPS) {
            branch = t->mode & UC_MODE_BIG_ENDIAN ? "\x10\0\0\3" : "\3\0\0\x10";
        } else {
            continue;
        }
        c.t = t;
        c.way = Protects;
        for (int i = 0; i < (ByNewPC + 1) * 2; i++) {
            const unsigned count = i & 1 ? Total : 0;
            uc_engine *uc = open_code(t);
            uc_hook hook;

            c.end = i / 2;
            c.at = Target;
            TEST_CASE_("%s%s%s", t->name, what[c.end], runs[count ? 1 : 0]);
            OK(uc_mem_write(uc, Code, branch, 4));
            run_target_fill(t, uc, slot, Total + 2);
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, slot, slot));
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_elsewhere, NULL,
                           Elsewhere + (Total - 2) * t->size,
                           Elsewhere + (Total - 2) * t->size));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_fetch, NULL, 1,
                           0));
            c.armed = true;
            c.fetches = 0;
            run_target_write(uc, t->reg, 0);
            check_end(uc,
                      uc_emu_start(uc, Code, Target + (Total - 2) * t->size, 0,
                                   count),
                      1, Total - 2);
            OK(uc_close(uc));
        }
    }
}

/* Gives the right to execute, and takes it away again. */
static bool on_each_fetch(uc_engine *uc, uc_mem_type type, uint64_t address,
                          int size, int64_t value, void *user_data)
{
    c.fetches++;
    OK(uc_mem_protect(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_protect(uc, Code, Size, UC_PROT_READ));
    return true;
}

/* The hook of a fetch that takes the code away has still allowed this fetch,
 * and is asked again for the next instruction. */
static void test_by_the_hook_of_the_fetch(void)
{
    FOREACH_RUN_TARGET(t)
    {
        const uint64_t last = Code + (Before + After) * t->size;
        const uint64_t at = Code + Before * t->size;

        c.t = t;
        c.way = Protects;
        c.end = NotGivenBack;
        for (int warm = 0; warm < 2; warm++) {
            uc_engine *uc = open_code(t);
            uint64_t value;
            uc_hook hook;

            TEST_CASE_("%s%s", t->name, warm ? ", after other runs" : "");
            run_target_fill(t, uc, Code, Before + After);
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, NULL, at, at));
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_told, NULL, Code, last));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_each_fetch,
                           NULL, 1, 0));
            for (int j = warm ? Warm : 0; j >= 0; j--) {
                c.armed = !j;
                c.fetches = c.told = 0;
                run_target_write(uc, t->reg, 0);
                OK(uc_emu_start(uc, Code | (uint64_t)t->isa_bit, last, 0, 0));
            }
            value = run_target_read(uc, t->reg);
            TEST_CHECK(value == Before + After && c.told == Before + After &&
                       c.fetches >= After);
            TEST_MSG("the register is %llu, %u instructions, %u fetches",
                     (unsigned long long)value, c.told, c.fetches);
            OK(uc_close(uc));
        }
    }
}

/* Gives the right to execute and takes it away again, until the fetch is of
 * the address: then it goes on elsewhere. */
static bool on_fetch_to_next(uc_engine *uc, uc_mem_type type, uint64_t address,
                             int size, int64_t value, void *user_data)
{
    const uint64_t *next = user_data;

    OK(uc_mem_protect(uc, Code, Size, UC_PROT_ALL));
    if (address == *next) {
        c.fetches++;
        run_target_write(uc, c.t->pc, Elsewhere);
    } else {
        OK(uc_mem_protect(uc, Code, Size, UC_PROT_READ));
    }
    return true;
}

/* The hook of a block takes the code away, and so does that of each fetch. The
 * run goes on elsewhere by the fetch where the next block begins, of which
 * nothing has been counted. */
static void test_fetch_of_the_next_block(void)
{
    enum { Adds = 2, InBlock = Adds + 1, Blocks = 6 };

    FOREACH_RUN_TARGET(t)
    {
        const uint64_t block = Adds * t->size + 2;
        const uint64_t next = Code + block;

        if (t->arch != UC_ARCH_X86) {
            continue;
        }
        c.t = t;
        c.way = Protects;
        c.end = NotGivenBack;
        for (int warm = 0; warm < 2; warm++) {
            uc_engine *uc = open_code(t);
            uint64_t value, pc;
            uc_hook hook;

            TEST_CASE_("%s%s", t->name, warm ? ", after other runs" : "");
            for (unsigned i = 0; i < Blocks; i++) {
                run_target_fill(t, uc, Code + i * block, Adds);
                /* jmp to the next block */
                OK(uc_mem_write(uc, Code + (i + 1) * block - 2, "\xeb\0", 2));
            }
            run_target_fill(t, uc, Elsewhere, Total + Beyond);
            c.at = Code;
            OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_code, NULL, Code,
                           Code));
            OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT, on_fetch_to_next,
                           (void *)&next, 1, 0));
            for (int j = warm ? Warm : 0; j >= 0; j--) {
                c.armed = !j;
                c.fetches = 0;
                run_target_write(uc, t->reg, 0);
                OK(uc_emu_start(uc, Code, Code + Blocks * block, 0, Total));
            }
            value = run_target_read(uc, t->reg);
            pc = run_target_read(uc, t->pc);
            TEST_CHECK(value == Adds + Total - InBlock && c.fetches == 1 &&
                       pc == Elsewhere + (Total - InBlock) * t->size);
            TEST_MSG("the register is %llu, the PC %llx, %u fetches of the "
                     "next block",
                     (unsigned long long)value, (unsigned long long)pc,
                     c.fetches);
            OK(uc_close(uc));
        }
    }
}

/* A jump to itself, and the callback of its hook, which changes it or asks to
 * be told of blocks. That holds from the next turn on. */
enum { Turns = 100, TooMany = Turns + 200 };

typedef struct Loop {
    const struct run_target *t;
    int way;
    unsigned turns, blocks;
} Loop;

enum { WrittenOver, WithBlockHook, WithStop, LoopWays };

static void on_loop_block(uc_engine *uc, uint64_t address, uint32_t size,
                          void *user_data)
{
    ((Loop *)user_data)->blocks++;
}

static void on_turn(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    Loop *loop = user_data;
    uc_hook hook;

    if (++loop->turns == TooMany) {
        OK(uc_emu_stop(uc));
    }
    if (loop->turns != Turns) {
        return;
    }
    switch (loop->way) {
    case WrittenOver:
        run_target_fill(loop->t, uc, Code,
                        (loop->t->loop_size + loop->t->size - 1) /
                            loop->t->size);
        break;
    case WithBlockHook:
        OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_loop_block, loop, 1, 0));
        break;
    case WithStop:
        OK(uc_emu_stop(uc));
        break;
    }
}

static void test_a_loop_that_runs(void)
{
    FOREACH_RUN_TARGET(t)
    {
        Loop loop = {t};

        for (loop.way = 0; loop.way < LoopWays; loop.way++) {
            uc_engine *uc;
            uc_hook hook;

            TEST_CASE_("%s, way %d", t->name, loop.way);
            loop.turns = loop.blocks = 0;
            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
            run_target_fill(t, uc, Code, 8);
            OK(uc_mem_write(uc, Code, t->loop, t->loop_size));
            run_target_write(uc, t->reg, 0);
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_turn, &loop, Code,
                           Code));
            OK(uc_emu_start(uc, Code | t->isa_bit, Code + 8 * t->size, 0, 0));
            if (loop.way == WrittenOver) {
                /* This turn is the last one. The hook is told of the new
                 * instruction, too. */
                TEST_CHECK(loop.turns == Turns + 1);
                TEST_CHECK(run_target_read(uc, t->pc) == Code + 8 * t->size);
                TEST_CHECK(run_target_read(uc, t->reg) >= 6);
            } else if (loop.way == WithBlockHook) {
                TEST_CHECK(loop.turns == TooMany);
                TEST_CHECK(loop.blocks == TooMany - Turns);
            } else {
                TEST_CHECK(loop.turns == Turns);
                TEST_CHECK(run_target_read(uc, t->pc) == Code);
            }
            TEST_MSG("%u turns, %u blocks, at %" PRIx64, loop.turns,
                     loop.blocks, run_target_read(uc, t->pc));
            OK(uc_close(uc));
        }
    }
}

/* A row of instructions makes more than one block, and the first one leads to
 * the second. A callback in the first one writes over both: the first one goes
 * on to its end and finds the new code there, a jump to itself. */
enum { Row = 1000, Calls = 3 };

typedef struct Pair {
    const struct run_target *t;
    uint64_t second;
    bool armed;
    unsigned told;
} Pair;

static void on_pair(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    static uint8_t code[4 * Row];
    Pair *pair = user_data;
    const struct run_target *t = pair->t;

    if (!pair->armed) {
        return;
    }
    if (address != Code) {
        if (++pair->told == Calls) {
            OK(uc_emu_stop(uc));
        }
        return;
    }
    OK(uc_mem_read(uc, Code, code, Row * t->size));
    memcpy(code + (pair->second - Code), t->loop, t->loop_size);
    OK(uc_mem_write(uc, Code, code, Row * t->size));
}

static void test_blocks_that_change_together(void)
{
    FOREACH_RUN_TARGET(t)
    {
        const uint64_t end = Code + Row * t->size;
        Pair pair = {t};
        uc_engine *uc;
        uc_hook hook;
        uc_tb block;
        uint64_t pc, reg;

        TEST_CASE_("%s", t->name);
        OK(uc_open(t->arch, t->mode, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        run_target_fill(t, uc, Code, Row);
        /* Runs with exits are translated from their first one. */
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, &end, 1));
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_pair, &pair, Code, Code));
        OK(uc_ctl_request_cache(uc, Code | t->isa_bit, &block));
        TEST_CHECK(block.size < Row * t->size);
        pair.second = Code + block.size;
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_pair, &pair, pair.second,
                       pair.second));
        /* The first one is the newer one, which a write to both drops first. */
        OK(uc_ctl_remove_cache(uc, Code, end));
        OK(uc_emu_start(uc, pair.second | t->isa_bit, 0, 0, 0));
        OK(uc_emu_start(uc, Code | t->isa_bit, 0, 0, 0));
        OK(uc_emu_start(uc, Code | t->isa_bit, 0, 0, 0));
        run_target_write(uc, t->reg, 0);
        pair.armed = true;
        OK(uc_emu_start(uc, Code | t->isa_bit, 0, 0, 0));
        pc = run_target_read(uc, t->pc);
        reg = run_target_read(uc, t->reg);
        TEST_CHECK(pair.told == Calls && pc == pair.second &&
                   (reg & 0xffff) == block.size / t->size);
        TEST_MSG("%u turns of the new block, at %" PRIx64 " and not %" PRIx64
                 ", %u instructions",
                 pair.told, pc, pair.second, (unsigned)reg);
        OK(uc_close(uc));
    }
}

/* Memory that must not be executed is refused each time, also when its page
 * is in the TLB. */
static void test_refused_again(void)
{
    FOREACH_RUN_TARGET(t)
    {
        uc_engine *uc;
        int i;

        TEST_CASE_("%s", t->name);
        OK(uc_open(t->arch, t->mode, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_READ | UC_PROT_WRITE));
        run_target_fill(t, uc, Code, 8);
        for (i = 0; i < 4; i++) {
            const uc_err err =
                uc_emu_start(uc, Code | t->isa_bit, Code + 4 * t->size, 0, 0);

            TEST_CHECK(err == (i < 3 ? UC_ERR_FETCH_PROT : UC_ERR_OK));
            TEST_CHECK(run_target_read(uc, t->pc) ==
                       Code + (i < 3 ? 0 : 4 * t->size));
            TEST_MSG("run %d: %s, at %" PRIx64, i, uc_strerror(err),
                     run_target_read(uc, t->pc));
            if (i == 2) {
                OK(uc_mem_protect(uc, Code, Size, UC_PROT_ALL));
            }
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_by_each_callback", test_by_each_callback},
    {"test_by_restored_memory", test_by_restored_memory},
    {"test_behind_a_call", test_behind_a_call},
    {"test_in_delay_slot", test_in_delay_slot},
    {"test_by_the_hook_of_the_fetch", test_by_the_hook_of_the_fetch},
    {"test_fetch_of_the_next_block", test_fetch_of_the_next_block},
    {"test_a_loop_that_runs", test_a_loop_that_runs},
    {"test_blocks_that_change_together", test_blocks_that_change_together},
    {"test_refused_again", test_refused_again},
    {NULL, NULL},
};
