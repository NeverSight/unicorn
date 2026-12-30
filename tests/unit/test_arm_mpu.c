/*
 * The regions of ARM's protected memory system (PMSAv7) against a model that
 * looks every byte up by itself, as the architecture manual describes it:
 * regions and subregions that are smaller than a page, accesses that reach
 * from one into another, and code that runs up to the end of its region.
 *
 * Created by NeverD contributors, 2026-12-27.
 */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

enum {
    Page = 0x1000,
    Code = 0x10000,
    Data = 0x40000,
    DataSize = 4 * Page,
    Regions = 8,
    /* The region of the code page, before all others. */
    CodeRegion = 15,
    /* rights */
    Read = 1,
    Write = 2,
    Execute = 4,
    /* exceptions */
    PrefetchAbort = 3,
    DataAbort = 4,
    None = -1,
    /* in CPSR */
    User = 0x10,
    Supervisor = 0x13,
    Thumb = 0x20,
    /* in SCTLR */
    Protect = 1 << 0,
    Background = 1 << 17
};

typedef struct {
    uint32_t base;
    /* the size as a power of two */
    unsigned bits;
    uint8_t disabled_parts;
    unsigned ap;
    bool xn;
    bool enabled;
} Region;

typedef struct {
    uc_engine *uc;
    int exception;
    bool background;
    Region regions[Regions];
} Core;

static uint64_t rng;

static uint32_t next_random(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 11);
}

static void on_exception(uc_engine *uc, uint32_t intno, void *user_data)
{
    ((Core *)user_data)->exception = (int)intno;
    uc_emu_stop(uc);
}

static void put_word(Core *c, uint32_t address, uint32_t value)
{
    arm_write_le32(c->uc, address, value);
}

static int run(Core *c, uint32_t mode, uint32_t begin, uint32_t end,
               size_t count)
{
    c->exception = None;
    OK(uc_reg_write(c->uc, UC_ARM_REG_CPSR, &mode));
    OK(uc_emu_start(c->uc, begin | (mode & Thumb ? 1 : 0), end, 0, count));
    return c->exception;
}

/* mcr p15, 0, r0, crn, crm, opc2 */
static void write_cp15(Core *c, unsigned crn, unsigned crm, unsigned opc2,
                       uint32_t value)
{
    put_word(c, Code, 0xee000f10 | crn << 16 | opc2 << 5 | crm);
    OK(uc_reg_write(c->uc, UC_ARM_REG_R0, &value));
    TEST_CHECK(run(c, Supervisor, Code, Code + 4, 0) == None);
}

static void write_region(Core *c, unsigned number, const Region *r)
{
    write_cp15(c, 6, 2, 0, number);
    /* never half new and half old */
    write_cp15(c, 6, 1, 2, 0);
    write_cp15(c, 6, 1, 0, r->base);
    write_cp15(c, 6, 1, 4, r->ap << 8 | (uint32_t)r->xn << 12);
    write_cp15(c, 6, 1, 2,
               (uint32_t)r->disabled_parts << 8 | (r->bits - 1) << 1 |
                   r->enabled);
}

static void set_protection(Core *c, bool background)
{
    c->background = background;
    write_cp15(c, 1, 0, 0, Protect | (background ? Background : 0));
}

static void random_region(Region *r)
{
    /* 32 bytes up to all of the data */
    r->bits = 5 + next_random() % 10;
    r->base = (Data + next_random() % DataSize) & ~((1u << r->bits) - 1);
    r->disabled_parts =
        r->bits >= 8 && next_random() % 2 ? (uint8_t)next_random() : 0;
    do {
        r->ap = next_random() % 7;
    } while (r->ap == 4);
    r->xn = next_random() % 4 == 0;
    r->enabled = next_random() % 8 != 0;
}

/* What the region of the highest number that has the byte permits. */
static int byte_rights(const Core *c, uint32_t address, bool user)
{
    static const uint8_t privileged_rights[] = {
        0, Read | Write, Read | Write, Read | Write, 0, Read, Read};
    static const uint8_t user_rights[] = {0, 0, Read, Read | Write, 0, 0, Read};

    for (int n = Regions - 1; n >= 0; n--) {
        const Region *r = &c->regions[n];
        const uint32_t offset = address - r->base;
        int rights;

        if (!r->enabled || offset >> r->bits ||
            (r->bits >= 8 &&
             (r->disabled_parts >> (offset >> (r->bits - 3)) & 1))) {
            continue;
        }
        rights = user ? user_rights[r->ap] : privileged_rights[r->ap];
        return rights | (rights & Read && !r->xn ? Execute : 0);
    }
    return !user && c->background ? Read | Write | Execute : 0;
}

static int rights(const Core *c, uint32_t address, unsigned size, bool user)
{
    int all = Read | Write | Execute;

    for (unsigned i = 0; i < size; i++) {
        all &= byte_rights(c, address + i, user);
    }
    return all;
}

static void show_regions(const Core *c)
{
    for (int n = Regions - 1; n >= 0; n--) {
        const Region *r = &c->regions[n];

        if (r->enabled) {
            TEST_MSG("region %d: %x, 2^%u bytes, parts without it %02x, AP "
                     "%u%s",
                     n, r->base, r->bits, r->disabled_parts, r->ap,
                     r->xn ? ", no code" : "");
        }
    }
}

static void open_core(Core *c)
{
    static const Region code = {Code, 12, 0, 3, false, true};
    uint8_t nops[Page];
    uc_hook hook;

    memset(c, 0, sizeof(*c));
    rng = 0x9e3779b97f4a7c15ull;
    for (unsigned i = 0; i < Page; i += 2) {
        nops[i] = 0x00;
        nops[i + 1] = 0xbf;
    }
    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &c->uc));
    OK(uc_ctl_set_cpu_model(c->uc, UC_CPU_ARM_CORTEX_R5));
    OK(uc_mem_map(c->uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(c->uc, Data, DataSize, UC_PROT_ALL));
    for (unsigned i = 0; i < DataSize; i += Page) {
        OK(uc_mem_write(c->uc, Data + i, nops, Page));
    }
    OK(uc_hook_add(c->uc, &hook, UC_HOOK_INTR, on_exception, c, 1, 0));
    write_region(c, CodeRegion, &code);
}

/* The regions are set one after another beside a cache that knows the pages
 * of earlier accesses. */
static void random_regions(Core *c)
{
    const unsigned changed = 1 + next_random() % Regions;

    for (unsigned i = 0; i < changed; i++) {
        const unsigned n = next_random() % Regions;

        random_region(&c->regions[n]);
        write_region(c, n, &c->regions[n]);
    }
    set_protection(c, next_random() % 2);
}

static uint32_t random_address(const Core *c, unsigned size)
{
    const Region *r = &c->regions[next_random() % Regions];
    uint32_t address = Data + next_random() % (DataSize - size);

    /* half of them near an end of a region or of one of its parts */
    if (next_random() % 2) {
        const unsigned part = r->bits >= 8 ? r->bits - 3 : r->bits;

        address = r->base + (next_random() % 9 << part) + next_random() % 8 - 4;
        if (address < Data || address > Data + DataSize - size) {
            address = Data + next_random() % 8;
        }
    }
    return address;
}

/* Loads and stores of one, two and four bytes, by the supervisor and with the
 * rights of the user. */
static void test_random_accesses(void)
{
    static const uint32_t insns[2][2][3] = {
        /* ldrb, ldrh, ldr r1, [r2]; strb, strh, str r1, [r2] */
        {{0xe5d21000, 0xe1d210b0, 0xe5921000},
         {0xe5c21000, 0xe1c210b0, 0xe5821000}},
        /* ldrbt, ldrht, ldrt r1, [r2]; strbt, strht, strt r1, [r2] */
        {{0xe4f21000, 0xe0f210b0, 0xe4b21000},
         {0xe4e21000, 0xe0e210b0, 0xe4a21000}}};
    Core c;

    open_core(&c);
    for (unsigned round = 0; round < 400; round++) {
        random_regions(&c);
        for (unsigned i = 0; i < 60; i++) {
            const unsigned log2 = next_random() % 3, size = 1u << log2;
            const bool user = next_random() % 2, store = next_random() % 2;
            const uint32_t address = random_address(&c, size);
            const bool permitted =
                rights(&c, address, size, user) & (store ? Write : Read);
            const uint32_t value = next_random();
            uint32_t before = 0, after = 0, loaded = value;
            const uint32_t mask = size == 4 ? ~0u : (1u << 8 * size) - 1;
            int exception;

            put_word(&c, Code, insns[user][store][log2]);
            OK(uc_mem_read(c.uc, address, &before, size));
            OK(uc_reg_write(c.uc, UC_ARM_REG_R1, &value));
            OK(uc_reg_write(c.uc, UC_ARM_REG_R2, &address));
            exception = run(&c, Supervisor, Code, Code + 4, 0);
            OK(uc_mem_read(c.uc, address, &after, size));
            OK(uc_reg_read(c.uc, UC_ARM_REG_R1, &loaded));
            if (!TEST_CHECK(exception == (permitted ? None : DataAbort))) {
                TEST_MSG("round %u: %s of %u bytes at %x by the %s is %s",
                         round, store ? "store" : "load", size, address,
                         user ? "user" : "supervisor",
                         permitted ? "refused" : "made");
                show_regions(&c);
                OK(uc_close(c.uc));
                return;
            }
            /* Short reads occupied the first bytes of each zeroed word. */
            TEST_CHECK(LEINT32(after) ==
                       (store && permitted ? value & mask : LEINT32(before)));
            TEST_CHECK(loaded ==
                       (store || !permitted ? value : LEINT32(before)));
            OK(uc_mem_write(c.uc, address, &before, size));
        }
    }
    OK(uc_close(c.uc));
}

/* Straight code runs up to the first instruction that has a byte without the
 * right to be executed, and no instruction behind that is asked for. */
static void test_random_code(void)
{
    /* nops, one of them of four bytes, and svc #0 behind them */
    enum { Length = 0x80, SupervisorCall = 2 };
    static const uint8_t svc[] = {0x00, 0xdf}, nop[] = {0x00, 0xbf};
    static const uint32_t wide_nop = 0x8000f3af, nops = 0xbf00bf00;
    Core c;

    open_core(&c);
    for (unsigned round = 0; round < 400; round++) {
        random_regions(&c);
        for (unsigned i = 0; i < 20; i++) {
            const bool user = next_random() % 2;
            const uint32_t begin = random_address(&c, Length + 4) & ~1u;
            const uint32_t last = begin + Length;
            const uint32_t wide =
                begin + 2 * (next_random() % (Length / 2 - 1));
            uint32_t end = begin, pc = 0;
            int expected = PrefetchAbort, exception;

            put_word(&c, wide, wide_nop);
            OK(uc_mem_write(c.uc, last, svc, sizeof(svc)));
            while (rights(&c, end, end == wide ? 4 : 2, user) & Execute) {
                end += end == wide ? 4 : 2;
                if (end == last + 2) {
                    expected = SupervisorCall;
                    break;
                }
            }
            exception = run(&c, (user ? User : Supervisor) | Thumb, begin,
                            Data + DataSize, 0);
            OK(uc_reg_read(c.uc, UC_ARM_REG_PC, &pc));
            OK(uc_mem_write(c.uc, last, nop, sizeof(nop)));
            put_word(&c, wide, nops);
            if (!TEST_CHECK(pc == end && exception == expected)) {
                TEST_MSG("round %u: code of the %s from %x ends at %x with "
                         "exception %d, not at %x with %d",
                         round, user ? "user" : "supervisor", begin, pc,
                         exception, end, expected);
                show_regions(&c);
                OK(uc_close(c.uc));
                return;
            }
        }
    }
    OK(uc_close(c.uc));
}

TEST_LIST = {{"random_accesses", test_random_accesses},
             {"random_code", test_random_code},
             {NULL, NULL}};
