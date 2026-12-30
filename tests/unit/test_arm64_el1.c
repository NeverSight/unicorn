/* Original tests of the ARM64 engine's exception level 1: returns from
 * exceptions, translation tables of every granule and size, and tags of
 * pointers, NeverD contributors, 2026-12-27. Licensed under the same terms as
 * the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-30: descriptors and PSTATE. */
#include "test_arm_values.h"

enum {
    Code = 0x10000,
    CodeSize = 0x10000,
    Stack = 0x7000,     /* of exception level 1 */
    UserStack = 0x5000, /* of level 0 */
    Pool = 0x1000000,   /* memory of the tables */
    PoolSize = 0x1000000,
    DataSize = 0x10000, /* a page of the largest granule */
};

static uint32_t seed;

static uint32_t next(void)
{
    seed = seed * 1103515245 + 12345;
    return seed >> 8;
}

static uint64_t next64(void)
{
    const uint64_t high = next();

    return high << 44 ^ (uint64_t)next() << 22 ^ next();
}

static void write_sysreg(uc_engine *uc, unsigned crn, unsigned op2,
                         uint64_t value)
{
    uc_arm64_cp_reg reg = {.op0 = 3, .crn = crn, .op2 = op2, .val = value};

    OK(uc_reg_write(uc, UC_ARM64_REG_CP_REG, &reg));
}

static void switch_mmu(uc_engine *uc, bool on)
{
    uc_arm64_cp_reg control = {.op0 = 3, .crn = 1};

    OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &control));
    write_sysreg(uc, 1, 0, on ? control.val | 1 : control.val & ~1ULL);
}

static void write_reg(uc_engine *uc, int reg, uint64_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static uint64_t read_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static uc_engine *open_with_code(const uint32_t *code, size_t count)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_mem_map(uc, Code, CodeSize, UC_PROT_ALL));
    arm_write_words(uc, Code, code, count);
    return uc;
}

/* A return to the same level, and to the level below: the stack pointer and
 * the state are those that the saved state asks for. */
static void test_exception_return(void)
{
    /* msr spsr_el1, x0; msr elr_el1, x1; msr sp_el0, x2; eret; nop;
     * mov x3, sp */
    static const uint32_t code[] = {0xd5184000, 0xd5184021, 0xd5184102,
                                    0xd69f03e0, 0xd503201f, 0x910003e3};
    static const struct {
        uint64_t state, stack;
    } returns[] = {
        {0x3c5, Stack},               /* EL1h */
        {0x3c4, UserStack},           /* EL1t */
        {0x3c0, UserStack},           /* EL0t */
        {0xa00003c4, UserStack},      /* EL1t, with flags */
        {0x3c4 | 1 << 21, UserStack}, /* no single step is under way */
    };

    for (unsigned i = 0; i < sizeof(returns) / sizeof(*returns); i++) {
        const uint64_t expected = returns[i].state & ~(uint64_t)(1 << 21);
        uc_engine *uc = open_with_code(code, sizeof(code) / sizeof(*code));
        uint64_t stack;
        uint32_t state = 0;

        write_reg(uc, UC_ARM64_REG_SP, Stack);
        write_reg(uc, UC_ARM64_REG_X0, returns[i].state);
        write_reg(uc, UC_ARM64_REG_X1, Code + 20);
        write_reg(uc, UC_ARM64_REG_X2, UserStack);
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        stack = read_reg(uc, UC_ARM64_REG_X3);
        OK(uc_reg_read(uc, UC_ARM64_REG_PSTATE, &state));
        TEST_CHECK(stack == returns[i].stack && state == expected);
        TEST_MSG("%" PRIx64 ": the state %" PRIx64 ", the stack at %" PRIx64,
                 returns[i].state, (uint64_t)state, stack);
        OK(uc_close(uc));
    }
}

/* The tables of one address space, with one granule and size of addresses for
 * both of its halves */
struct space {
    uc_engine *uc;
    unsigned granule; /* bits of an address in a page */
    unsigned size;    /* bits of an address in a half */
    uint64_t used;    /* of the pool */
    uint64_t roots[2];
};

static uint64_t new_table(struct space *s)
{
    const uint64_t table = Pool + s->used;

    s->used += (uint64_t)1 << s->granule;
    TEST_ASSERT(s->used <= PoolSize);
    return table;
}

static unsigned first_level(const struct space *s)
{
    const unsigned stride = s->granule - 3;

    return 4 - (s->size - s->granule + stride - 1) / stride;
}

static unsigned level_shift(const struct space *s, unsigned level)
{
    return s->granule + (3 - level) * (s->granule - 3);
}

/* Where the descriptor of an address is at a level, with the tables that lead
 * there, or 0 if the address is in a block of a level above. */
static uint64_t descriptor_of(struct space *s, uint64_t address, unsigned leaf)
{
    const uint64_t inside = address & (((uint64_t)1 << s->size) - 1);
    uint64_t table = s->roots[address >> 63], at;

    for (unsigned level = first_level(s);; level++) {
        const uint64_t mask = ((uint64_t)1 << (s->granule - 3)) - 1;
        uint64_t next_table;

        at = table + ((inside >> level_shift(s, level)) & mask) * 8;
        if (level == leaf) {
            return at;
        }
        next_table = arm_read_le64(s->uc, at);
        if ((next_table & 3) == 1) {
            return 0;
        }
        if (!(next_table & 1)) {
            next_table = new_table(s) | 3;
            arm_write_le64(s->uc, at, next_table);
        }
        table = next_table & ~(uint64_t)3;
    }
}

static bool is_free(struct space *s, uint64_t address, unsigned leaf)
{
    const uint64_t at = descriptor_of(s, address, leaf);
    uint64_t entry = 1;

    if (at) {
        entry = arm_read_le64(s->uc, at);
    }
    return !(entry & 1);
}

static void map(struct space *s, uint64_t address, uint64_t physical,
                unsigned leaf)
{
    const uint64_t inside = ((uint64_t)1 << level_shift(s, leaf)) - 1;
    /* accessed, and a page or a block */
    const uint64_t entry = (physical & ~inside) | 0x401 | (leaf == 3 ? 2 : 0);

    arm_write_le64(s->uc, descriptor_of(s, address, leaf), entry);
}

/* tags: which halves ignore the top byte of an address */
static void open_space(struct space *s, uc_engine *uc, unsigned granule,
                       unsigned size, unsigned tags)
{
    static const unsigned low[] = {0, 2, 1}, high[] = {2, 1, 3};
    const unsigned kind = (granule - 12) / 2;
    static uint8_t nothing[PoolSize];

    *s = (struct space){.uc = uc, .granule = granule, .size = size};
    OK(uc_mem_write(uc, Pool, nothing, sizeof(nothing)));
    s->roots[0] = new_table(s);
    s->roots[1] = new_table(s);
    write_sysreg(uc, 2, 2,
                 (uint64_t)tags << 37 | (uint64_t)high[kind] << 30 |
                     (uint64_t)(64 - size) << 16 | (uint64_t)low[kind] << 14 |
                     (64 - size));
    write_sysreg(uc, 2, 0, s->roots[0]);
    write_sysreg(uc, 2, 1, s->roots[1]);
    map(s, Code, Code, 3);
    switch_mmu(uc, true);
}

static void count_exception(uc_engine *uc, uint32_t number, void *user_data)
{
    *(uint32_t *)user_data = number;
    OK(uc_emu_stop(uc));
}

enum { NoException = -1, DataAbort = 4 };

/* ldr w1, [x2]: the exception that it raises, or none */
static int load(uc_engine *uc, uint64_t address, uint32_t *word)
{
    uint32_t number = NoException;
    uc_hook hook;

    write_reg(uc, UC_ARM64_REG_X1, 0);
    write_reg(uc, UC_ARM64_REG_X2, address);
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, count_exception, &number, 1, 0));
    OK(uc_emu_start(uc, Code, Code + 4, 0, 0));
    OK(uc_hook_del(uc, hook));
    *word = (uint32_t)read_reg(uc, UC_ARM64_REG_X1);
    return (int)number;
}

/* An address in one of the halves: its bits above are all zero or all one. */
static uint64_t random_address(const struct space *s)
{
    const uint64_t mask = ((uint64_t)1 << s->size) - 1;

    return next() & 1 ? next64() | ~mask : next64() & mask;
}

static void check_load(struct space *s, uint64_t address, uint32_t expected,
                       const char *what)
{
    uint32_t word;
    const int number = load(s->uc, address, &word);

    TEST_CHECK(number == NoException && word == expected);
    TEST_MSG("%s at %" PRIx64 ": exception %d, %x, not %x; %u bits, granule "
             "%u",
             what, address, number, word, expected, s->size, s->granule);
}

/* Random addresses in random tables of all granules and sizes, with pages and
 * blocks, tags, and entries that a program changes. */
static void test_tables(void)
{
    /* ldr w1, [x2]; tlbi vae1, x3 */
    static const uint32_t code[] = {0xb9400041, 0xd5088723};
    uc_engine *uc = open_with_code(code, sizeof(code) / sizeof(*code));

    unsigned checked = 0;

    seed = 1;
    OK(uc_mem_map(uc, Pool, PoolSize, UC_PROT_ALL));
    for (unsigned round = 0; round < 240; round++) {
        const unsigned granule = 12 + round % 3 * 2;
        const unsigned size = 25 + next() % 24;
        const unsigned tags = next() & 3;
        struct space s;

        open_space(&s, uc, granule, size, tags);
        for (unsigned i = 0; i < 4; i++) {
            /* a block has a level that the tables have */
            const unsigned levels[] = {3, 2, granule == 12 ? 1 : 2};
            const unsigned leaf = levels[next() % 3];
            const uint64_t address = random_address(&s) & ~(uint64_t)3;
            const uint64_t tag = (uint64_t)(1 + next() % 255) << 56;
            const bool ignored = tags >> (address >> 63) & 1;
            uint64_t inside, places[2];
            uint32_t words[2], word;

            if (leaf < first_level(&s) || !is_free(&s, address, leaf)) {
                continue;
            }
            checked++;
            inside = ((uint64_t)1 << level_shift(&s, leaf)) - 1;
            for (unsigned k = 0; k < 2; k++) {
                /* above all other memory, and with 40 bits */
                places[k] = ((uint64_t)(4 + k * 4 + next() % 4) << 36 |
                             (next64() & 0xfffffffffULL & ~inside)) |
                            (address & inside);
                OK(uc_mem_map(uc, places[k] & ~(uint64_t)(DataSize - 1),
                              DataSize, UC_PROT_ALL));
                words[k] = next() | 1;
                arm_write_le32(uc, places[k], words[k]);
            }
            map(&s, address, places[0], leaf);
            /* The entries of the round before have gone with its registers;
             * an address that had no entry has none in the TLB. */
            check_load(&s, address, words[0], "a load");
            if (ignored) {
                check_load(&s, address ^ tag, words[0], "a load with a tag");
            } else {
                TEST_CHECK(load(uc, address ^ tag, &word) == DataAbort);
                TEST_MSG("a tag that counts at %" PRIx64, address ^ tag);
            }
            map(&s, address, places[1], leaf);
            write_reg(uc, UC_ARM64_REG_X3, address >> 12 & 0xfffffffffffULL);
            OK(uc_emu_start(uc, Code + 4, Code + 8, 0, 0));
            if (ignored) {
                check_load(&s, address ^ tag, words[1],
                           "a load with a tag behind a change");
            }
            check_load(&s, address, words[1], "a load behind a change");
            /* An address beyond the half is in none. */
            if (size < 48) {
                TEST_CHECK(load(uc, address ^ (uint64_t)1 << size, &word) ==
                           DataAbort);
                TEST_MSG("%" PRIx64 " is beyond %u bits",
                         address ^ (uint64_t)1 << size, size);
            }
            for (unsigned k = 0; k < 2; k++) {
                OK(uc_mem_unmap(uc, places[k] & ~(uint64_t)(DataSize - 1),
                                DataSize));
            }
        }
        switch_mmu(uc, false);
    }
    TEST_CHECK(checked > 500);
    TEST_MSG("only %u addresses", checked);
    OK(uc_close(uc));
}

/* Without the MMU a program has memory at every address, and the top byte is
 * ignored if the control register says so. */
static void test_tags_without_mmu(void)
{
    static const uint64_t places[] = {0x400000, 0x7fffffff0000,
                                      0x7f000000000000, 0xffff800000000000,
                                      0xffffffffffff0000};
    static const uint32_t code[] = {0xb9400041}; /* ldr w1, [x2] */
    uc_engine *uc = open_with_code(code, sizeof(code) / sizeof(*code));

    for (unsigned i = 0; i < sizeof(places) / sizeof(*places); i++) {
        const uint32_t expected = 0x11111111 * (i + 1);

        OK(uc_mem_map(uc, places[i], 0x1000, UC_PROT_ALL));
        arm_write_le32(uc, places[i] + 0x10, expected);
    }
    for (unsigned round = 0; round < 8; round++) {
        /* The second time without a change of the register */
        const unsigned tags = round >> 1;

        write_sysreg(uc, 2, 2, (uint64_t)tags << 37);
        for (unsigned i = 0; i < sizeof(places) / sizeof(*places); i++) {
            const uint64_t address = places[i] + 0x10;
            const uint64_t tagged = address ^ (uint64_t)0x5a << 56;
            const uint32_t expected = 0x11111111 * (i + 1);
            uint32_t word = 0;

            write_reg(uc, UC_ARM64_REG_X2, address);
            OK(uc_emu_start(uc, Code, Code + 4, 0, 0));
            word = (uint32_t)read_reg(uc, UC_ARM64_REG_X1);
            TEST_CHECK(word == expected);
            TEST_MSG("%" PRIx64 ": %x, not %x", address, word, expected);
            write_reg(uc, UC_ARM64_REG_X1, 0);
            write_reg(uc, UC_ARM64_REG_X2, tagged);
            if (tags >> (address >> 55 & 1) & 1) {
                OK(uc_emu_start(uc, Code, Code + 4, 0, 0));
                word = (uint32_t)read_reg(uc, UC_ARM64_REG_X1);
                TEST_CHECK(word == expected);
                TEST_MSG("%" PRIx64 ": %x, not %x", tagged, word, expected);
            } else {
                uc_assert_err(UC_ERR_READ_UNMAPPED,
                              uc_emu_start(uc, Code, Code + 4, 0, 0));
            }
        }
    }
    OK(uc_close(uc));
}

/* The exception that a run of one instruction raises, or none */
static int step(uc_engine *uc, uint64_t address)
{
    uint32_t number = NoException;
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, count_exception, &number, 1, 0));
    OK(uc_emu_start(uc, address, address + 4, 0, 0));
    OK(uc_hook_del(uc, hook));
    return (int)number;
}

/* What a page and the tables that lead to it permit at both levels, by
 * AArch64.CheckPermission() of the architecture manual */
static void test_permissions(void)
{
    /* ldr w1, [x2]; str w1, [x2] */
    static const uint32_t code[] = {0xb9400041, 0xb9000041};
    static const uint32_t nop = 0xd503201f;
    enum { Target = 0x40000000, Physical = 0x3000000, PrefetchAbort = 3 };
    uc_engine *uc = open_with_code(code, sizeof(code) / sizeof(*code));
    uint64_t of_code, of_table, of_page, table, entry;
    struct space s;

    OK(uc_mem_map(uc, Pool, PoolSize, UC_PROT_ALL));
    OK(uc_mem_map(uc, Physical, 0x1000, UC_PROT_ALL));
    arm_write_le32(uc, Physical, nop);
    open_space(&s, uc, 12, 39, 0);
    /* Both levels may execute a page that both may read only. */
    of_code = descriptor_of(&s, Code, 3);
    entry = Code | 0x4c3;
    arm_write_le64(uc, of_code, entry);
    of_page = descriptor_of(&s, Target, 3);
    of_table = descriptor_of(&s, Target, 2);
    table = arm_read_le64(uc, of_table);

    for (unsigned kind = 0; kind < 256; kind++) {
        const unsigned access = kind & 3, below = kind >> 2 & 3;
        const bool pxn = kind & 16, uxn = kind & 32;
        const uint64_t never = kind >> 6 & 3; /* of the table */
        const bool writable = !(access & 2) && !(below & 2);
        const bool user = (access & 1) && !(below & 1);

        entry = Physical | 0x403 | access << 6 | (uint64_t)pxn << 53 |
                (uint64_t)uxn << 54;
        arm_write_le64(uc, of_page, entry);
        entry = table | (uint64_t)below << 61 | never << 59;
        arm_write_le64(uc, of_table, entry);
        OK(uc_ctl_flush_tlb(uc));
        for (unsigned way = 0; way < 4; way++) {
            const bool level = way & 1, wxn = way & 2;
            const bool load = level || user;
            const bool store = writable && (level || user);
            const bool fetch =
                !(level ? pxn || (never & 1) || (writable && user)
                        : uxn || (never & 2)) &&
                !(wxn && store);
            uc_arm64_cp_reg control = {.op0 = 3, .crn = 1};
            uint32_t state = level ? 0x3c5 : 0x3c0;
            int raised[3];

            OK(uc_reg_read(uc, UC_ARM64_REG_CP_REG, &control));
            write_sysreg(uc, 1, 0,
                         (control.val & ~(1ULL << 19)) | (uint64_t)wxn << 19);
            OK(uc_reg_write(uc, UC_ARM64_REG_PSTATE, &state));
            write_reg(uc, UC_ARM64_REG_X1, nop);
            write_reg(uc, UC_ARM64_REG_X2, Target);
            raised[0] = step(uc, Code);
            raised[1] = step(uc, Code + 4);
            raised[2] = step(uc, Target);
            TEST_CHECK(raised[0] == (load ? NoException : DataAbort) &&
                       raised[1] == (store ? NoException : DataAbort) &&
                       raised[2] == (fetch ? NoException : PrefetchAbort));
            TEST_MSG("level %d, WXN %d, AP %u, APTable %u, PXN %d, UXN %d, "
                     "for the table %u: %d %d %d, not %d %d %d",
                     level, wxn, access, below, pxn, uxn, (unsigned)never,
                     raised[0] == NoException, raised[1] == NoException,
                     raised[2] == NoException, load, store, fetch);
        }
    }
    OK(uc_close(uc));
}

TEST_LIST = {{"exception_return", test_exception_return},
             {"tables", test_tables},
             {"permissions", test_permissions},
             {"tags_without_mmu", test_tags_without_mmu},
             {NULL, NULL}};
