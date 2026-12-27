/* Original tests of the 68040's address translation against a model of the
 * tables, the history bits and the transparent registers of its manual,
 * NeverD contributors, 2026-12-27. Licensed under the same terms as the Unicorn
 * unit tests. */
#include "unicorn_test.h"

enum {
    Code = 0x10000,
    Tables = 0x20000,
    Roots = Tables,             /* two of 512 bytes: user, supervisor */
    Pointers = Tables + 0x1000, /* four of 512 bytes */
    Pages = Tables + 0x2000,    /* four of 256 bytes */
    Shared = Tables + 0x3000,   /* that indirect descriptors point to */
    TablesSize = 0x4000,
    Frames = 0x100000,
    FramesSize = 0x40000,
    CodeOffset = 0x40, /* of a page's instructions */
};

/* The logical addresses are in a few blocks of 32 MB; the memory there is for
 * the transparent registers. */
enum { FirstRoot = 1, RootCount = 3, Pick = 4, BlockSize = 4 << 18 };

enum { U = 1 << 3, W = 1 << 2, M = 1 << 4, S = 1 << 7 };

enum kind { Load, Store, Fetch, TestRead, TestWrite, KindCount };

struct mmu {
    uint32_t tc, urp, srp, itt[2], dtt[2];
    uint32_t tables[TablesSize / 4];
};

struct access {
    enum kind kind;
    bool super;
    uint32_t address, value;
};

struct outcome {
    bool fault, transparent;
    uint32_t physical, status; /* of PTEST */
};

static uint32_t seed;

static uint32_t next(void)
{
    seed = seed * 1103515245 + 12345;
    return seed >> 8;
}

static bool chance(unsigned percent)
{
    return next() % 100 < percent;
}

/* What the memory at a physical address holds */
static uint32_t word_at(uint32_t address)
{
    return (address ^ 0x5a5a5a5a) * 0x9e3779b1u;
}

static bool matches(uint32_t ttr, const struct access *a)
{
    const uint32_t ignored = (ttr >> 16 & 0xff) << 24 | 0xffffff;

    if (!(ttr & 0x8000) || ((ttr ^ a->address) & ~ignored)) {
        return false;
    }
    return ttr & 0x4000 || a->super == !!(ttr & 0x2000);
}

static uint32_t *descriptor(struct mmu *m, uint32_t address)
{
    return &m->tables[(address - Tables) / 4];
}

/* Figures 3-9, 3-10 and 3-22 of the MC68040 User's Manual */
static struct outcome translate(struct mmu *m, const struct access *a)
{
    const uint32_t *ttr = a->kind == Fetch ? m->itt : m->dtt;
    const bool write = a->kind == Store || a->kind == TestWrite;
    const bool large = m->tc & 0x4000;
    const unsigned page_bits = large ? 13 : 12;
    struct outcome o = {.fault = true};
    uint32_t protected = 0, *d, at;

    for (unsigned i = 0; i < 2; i++) {
        if (matches(ttr[i], a)) {
            o.fault = write && (ttr[i] & W);
            o.transparent = true;
            o.physical = a->address;
            o.status = 3;
            return o;
        }
    }
    if (!(m->tc & 0x8000)) {
        o.fault = false;
        o.transparent = true;
        o.physical = a->address;
        return o;
    }
    at = (a->super ? m->srp : m->urp) + (a->address >> 25) * 4;
    d = descriptor(m, at);
    if (!(*d & 2)) {
        return o;
    }
    *d |= U;
    protected |= *d & W;
    at = (*d & ~0x1ffu) + (a->address >> 18 & 127) * 4;
    d = descriptor(m, at);
    if (!(*d & 2)) {
        return o;
    }
    *d |= U;
    protected |= *d & W;
    at = large ? (*d & ~0x7fu) + (a->address >> 13 & 31) * 4
               : (*d & ~0xffu) + (a->address >> 12 & 63) * 4;
    d = descriptor(m, at);
    if ((*d & 3) == 2) {
        d = descriptor(m, *d & ~3u);
        if ((*d & 3) == 2) {
            return o;
        }
    }
    if (!(*d & 3)) {
        return o;
    }
    protected |= *d & W;
    o.fault = (write && protected) || ((*d & S) && !a->super);
    *d |= write && !o.fault ? U | M : U;
    o.physical =
        (*d >> page_bits << page_bits) + (a->address & ((1u << page_bits) - 1));
    o.status = (o.physical & ~0xfffu) | (*d & 0x7f0) | protected | 1;
    if (large) {
        /* The manual leaves this bit undefined. */
        o.status &= ~0x1000u;
    }
    return o;
}

static uint32_t page_descriptor(void)
{
    const uint32_t history[] = {0, U, U | M};
    uint32_t value = Frames + (next() % FramesSize & ~0xfffu);

    value |= history[next() % 3] | (next() & 0xf60);
    if (chance(15)) {
        value |= W;
    }
    if (chance(20)) {
        value |= S;
    }
    return value | (chance(50) ? 1 : 3);
}

static uint32_t table_descriptor(uint32_t table)
{
    uint32_t value = table | (next() & 0x70);

    if (chance(50)) {
        value |= U;
    }
    if (chance(8)) {
        value |= W;
    }
    return value | (chance(90) ? 2 | (next() & 1) : next() & 1);
}

static uint32_t transparent_register(void)
{
    uint32_t value = (FirstRoot + next() % RootCount) << 25 | (next() & 0x360);

    if (chance(30)) {
        value |= 0x8000;
    }
    if (chance(20)) {
        value |= 2 << 16; /* the block of 32 MB beside it as well */
    }
    if (chance(30)) {
        value |= W;
    }
    return value | (next() & 3) << 13;
}

static void make_tables(struct mmu *m)
{
    memset(m, 0, sizeof(*m));
    for (unsigned i = 0; i < 2; i++) {
        for (unsigned k = 0; k < RootCount; k++) {
            *descriptor(m, Roots + i * 0x200 + (FirstRoot + k) * 4) =
                table_descriptor(Pointers + next() % 4 * 0x200);
        }
    }
    for (unsigned i = 0; i < 4 * Pick; i++) {
        *descriptor(m, Pointers + i / Pick * 0x200 + i % Pick * 4) =
            table_descriptor(Pages + next() % 4 * 0x100);
        *descriptor(m, Pages + i / Pick * 0x100 + i % Pick * 4) =
            chance(12)   ? next() & ~3u
            : chance(25) ? (Shared + next() % 16 * 4) | 2
                         : page_descriptor();
        *descriptor(m, Shared + i * 4) =
            chance(15) ? next() & ~1u : page_descriptor();
    }
    m->urp = Roots;
    m->srp = Roots + 0x200;
    m->tc = (chance(92) ? 0x8000 : 0) | (chance(40) ? 0x4000 : 0);
    for (unsigned i = 0; i < 2; i++) {
        m->itt[i] = transparent_register();
        m->dtt[i] = transparent_register();
    }
    /* The test's own instructions */
    m->itt[0] = 0xa000;
}

static void put(uc_engine *uc, uint32_t address, uint32_t value)
{
    const uint8_t bytes[] = {(uint8_t)(value >> 24), (uint8_t)(value >> 16),
                             (uint8_t)(value >> 8), (uint8_t)value};

    OK(uc_mem_write(uc, address, bytes, 4));
}

static uint32_t get(uc_engine *uc, uint32_t address)
{
    uint8_t bytes[4];

    OK(uc_mem_read(uc, address, bytes, 4));
    return (uint32_t)bytes[0] << 24 | bytes[1] << 16 | bytes[2] << 8 | bytes[3];
}

static void write_reg(uc_engine *uc, int reg, uint32_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

/* Every word tells its address, but for the instructions of each page: move.l
 * #word, d1; trap #0. */
static void fill(uc_engine *uc, uint32_t begin, uint32_t size)
{
    uint8_t *bytes = malloc(size);

    for (uint32_t i = 0; i < size; i += 4) {
        const uint32_t word = word_at(begin + i);

        bytes[i] = word >> 24;
        bytes[i + 1] = word >> 16;
        bytes[i + 2] = word >> 8;
        bytes[i + 3] = word;
    }
    for (uint32_t i = CodeOffset; i < size; i += 0x1000) {
        const uint32_t word = word_at(begin + i);
        const uint8_t code[] = {0x22,      0x3c, word >> 24, word >> 16,
                                word >> 8, word, 0x4e,       0x40};

        memcpy(bytes + i, code, sizeof(code));
    }
    OK(uc_mem_write(uc, begin, bytes, size));
    free(bytes);
}

static void take_exception(uc_engine *uc, uint32_t number, void *user_data)
{
    *(uint32_t *)user_data = number;
    OK(uc_emu_stop(uc));
}

static const char *const names[] = {"load", "store", "fetch", "ptestr",
                                    "ptestw"};

static void check_access(uc_engine *uc, struct mmu *m, const struct access *a,
                         uint32_t *exception, unsigned round)
{
    enum { AccessError = 2, Trap = 32 };
    const struct outcome o = translate(m, a);
    uint32_t begin = Code + a->kind * 0x10, result = 0;
    bool right;

    if (a->kind == Fetch) {
        begin = a->address;
    }
    *exception = 0;
    write_reg(uc, UC_M68K_REG_SR,
              a->kind == Fetch && !a->super ? 0x700 : 0x2700);
    write_reg(uc, UC_M68K_REG_CR_SFC, a->super ? 5 : 1);
    write_reg(uc, UC_M68K_REG_CR_DFC, a->super ? 5 : 1);
    write_reg(uc, UC_M68K_REG_A0, a->address);
    write_reg(uc, UC_M68K_REG_D1, a->value);
    /* Not at an end: all of them leave with an exception. */
    OK(uc_emu_start(uc, begin, 0xfffffffe, 0, 0));
    OK(uc_reg_read(uc, UC_M68K_REG_D1, &result));
    if (a->kind == TestRead || a->kind == TestWrite) {
        uint32_t status = result;

        if (m->tc & 0x4000 && !(status & 2)) {
            status &= ~0x1000u;
        }
        right = *exception == Trap && (status == o.status || !(m->tc & 0x8000));
        result = status;
    } else if (o.fault) {
        right = *exception == AccessError && result == a->value;
    } else if (a->kind == Store) {
        right = *exception == Trap && get(uc, o.physical) == a->value;
        put(uc, o.physical, word_at(o.physical));
    } else {
        right = *exception == Trap && result == word_at(o.physical);
    }
    TEST_CHECK(right);
    TEST_MSG("round %u, %s %s at %x: exception %u, %x; physical %x, status "
             "%x, fault %d",
             round, a->super ? "supervisor" : "user", names[a->kind],
             a->address, *exception, result, o.physical, o.status, o.fault);
}

static void write_mmu(uc_engine *uc, const struct mmu *m, bool program)
{
    static const int regs[] = {UC_M68K_REG_CR_TC,   UC_M68K_REG_CR_ITT0,
                               UC_M68K_REG_CR_ITT1, UC_M68K_REG_CR_DTT0,
                               UC_M68K_REG_CR_DTT1, UC_M68K_REG_CR_URP,
                               UC_M68K_REG_CR_SRP};
    static const uint32_t numbers[] = {3, 4, 5, 6, 7, 0x806, 0x807};
    const uint32_t values[] = {m->tc,     m->itt[0], m->itt[1], m->dtt[0],
                               m->dtt[1], m->urp,    m->srp};

    for (unsigned i = 0; i < 7; i++) {
        if (program) {
            /* movec d1, <register>; trap #0 */
            put(uc, Code + 0x100, 0x4e7b1000 | numbers[i]);
            put(uc, Code + 0x104, 0x4e404e40);
            write_reg(uc, UC_M68K_REG_SR, 0x2700);
            write_reg(uc, UC_M68K_REG_D1, values[i]);
            OK(uc_emu_start(uc, Code + 0x100, 0xfffffffe, 0, 0));
        } else if (i == 0) {
            const uint16_t tc = (uint16_t)values[0];

            OK(uc_reg_write(uc, regs[i], &tc));
        } else {
            write_reg(uc, regs[i], values[i]);
        }
    }
}

/* Random tables and accesses of both modes, that share the TLB */
static void test_random_tables(void)
{
    /* moves.l (a0), d1; moves.l d1, (a0); ptestr (a0); movec mmusr, d1;
     * ptestw (a0); movec mmusr, d1, each with a trap #0 behind it */
    static const char code[][9] = {
        "\x0e\x90\x10\x00\x4e\x40\x4e\x40", "\x0e\x90\x18\x00\x4e\x40\x4e\x40",
        "\x4e\x40\x4e\x40\x4e\x40\x4e\x40", "\xf5\x68\x4e\x7a\x18\x05\x4e\x40",
        "\xf5\x48\x4e\x7a\x18\x05\x4e\x40"};
    static struct mmu m;
    uint32_t exception;
    uc_engine *uc;
    uc_hook hook;

    seed = 40;
    OK(uc_open(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_M68K_M68040));
    OK(uc_mem_map(uc, Code, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, Tables, TablesSize, UC_PROT_ALL));
    OK(uc_mem_map(uc, Frames, FramesSize, UC_PROT_ALL));
    fill(uc, Frames, FramesSize);
    for (unsigned i = 0; i < RootCount; i++) {
        OK(uc_mem_map(uc, (FirstRoot + i) << 25, BlockSize, UC_PROT_ALL));
        fill(uc, (FirstRoot + i) << 25, BlockSize);
    }
    for (unsigned i = 0; i < KindCount; i++) {
        OK(uc_mem_write(uc, Code + i * 0x10, code[i], 8));
    }
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, take_exception, &exception, 1, 0));
    for (unsigned round = 0; round < 400; round++) {
        make_tables(&m);
        for (unsigned i = 0; i < TablesSize / 4; i++) {
            if (m.tables[i] != get(uc, Tables + i * 4)) {
                put(uc, Tables + i * 4, m.tables[i]);
            }
        }
        /* The registers change once by the API, once by a program that does
         * not flush anything. */
        OK(uc_ctl_flush_tlb(uc));
        write_mmu(uc, &m, round & 1);
        for (unsigned i = 0; i < 24; i++) {
            struct access a = {.kind = next() % KindCount,
                               .super = next() & 1,
                               .value = next() | 1};

            if (i == 12) {
                /* Other blocks are transparent now. */
                m.itt[1] = transparent_register();
                m.dtt[0] = transparent_register();
                m.dtt[1] = transparent_register();
                write_mmu(uc, &m, round & 2);
            }
            a.address = (FirstRoot + next() % RootCount) << 25 |
                        next() % Pick << 18 |
                        next() % Pick << (m.tc & 0x4000 ? 13 : 12) |
                        ((0x100 + next() % 0xf00) & ~3u);
            if (a.kind == Fetch) {
                a.address = (a.address & ~0xfffu) | CodeOffset;
            }
            check_access(uc, &m, &a, &exception, round);
        }
        for (unsigned i = 0; i < TablesSize / 4; i++) {
            const uint32_t now = get(uc, Tables + i * 4);

            TEST_CHECK(now == m.tables[i]);
            TEST_MSG("round %u: the descriptor at %x is %x, not %x", round,
                     Tables + i * 4, now, m.tables[i]);
        }
    }
    OK(uc_close(uc));
}

TEST_LIST = {{"random_tables", test_random_tables}, {NULL, NULL}};
