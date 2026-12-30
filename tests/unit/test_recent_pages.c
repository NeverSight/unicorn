/* Modified by NeverD contributors, 2026-12-30:
 * encode x86 and ARM memory in guest byte order. */
/* Generated code remembers for its accesses on which page they were last, and
 * goes there without a look into the address cache. What it remembers must not
 * outlive the translation, the rights, the memory or the hooks of a page. */
#include "access_targets.h"

enum {
    Data = 0x100000,
    Pages = 12, /* of Size bytes, more than the page of any target */
    Around = 8,
};

/* The last pages are spare. */
static uint8_t memory[(Pages + 4) * Size + 0x10000];
static uint8_t *page_of[Pages];

static uint8_t *host_page(int n)
{
    return memory + 0x10000 - (uintptr_t)memory % 0x10000 + (size_t)n * Size;
}

static uint8_t *host(uint64_t address)
{
    return page_of[(address - Data) / Size] + address % Size;
}

static void map_page(uc_engine *uc, int n, int from)
{
    page_of[n] = host_page(from);
    OK(uc_mem_map_ptr(uc, Data + n * Size, Size, UC_PROT_READ | UC_PROT_WRITE,
                      page_of[n]));
}

/* Neighbours for the guest are none in the host's memory: an access that goes
 * on behind the page that it began on is seen. */
static void map_pages(uc_engine *uc)
{
    int n;

    for (n = 0; n < Pages; n++) {
        map_page(uc, n, (n * 5 + 2) % Pages);
    }
}

/* They are, and an access remembers all of them at once. */
static void map_row(uc_engine *uc)
{
    int n;

    for (n = 0; n < Pages; n++) {
        map_page(uc, n, n);
    }
}

/* One access. The bytes are new ones each time, also those around it. */
static bool access_is_right(uc_engine *uc, const struct access *a, bool store,
                            uint64_t address)
{
    uint8_t want[16], got[16], around[2 * Around];
    unsigned i;

    fill(want, a->size);
    fill(around, sizeof(around));
    for (i = 0; i < Around; i++) {
        *host(address - 1 - i) = around[i];
        *host(address + a->size + i) = around[Around + i];
    }
    for (i = 0; i < a->size; i++) {
        *host(address + i) = store ? (uint8_t)~want[i] : want[i];
    }
    if (store) {
        put_value(uc, a, want);
    }
    if (run(uc, a, store, address) != UC_ERR_OK) {
        return false;
    }
    if (!store) {
        get_value(uc, a, got);
        return memcmp(got, want, a->size) == 0;
    }
    for (i = 0; i < a->size; i++) {
        if (*host(address + i) != want[i]) {
            return false;
        }
    }
    for (i = 0; i < Around; i++) {
        if (*host(address - 1 - i) != around[i] ||
            *host(address + a->size + i) != around[Around + i]) {
            return false;
        }
    }
    return true;
}

/* So often is an access made before anything is remembered for it: short x86
 * runs are not translated at first. */
static void warm(uc_engine *uc, const struct access *a, bool store,
                 uint64_t address)
{
    int i;

    for (i = 0; i < 100; i++) {
        OK(run(uc, a, store, address));
    }
}

/* Around the end of a page, coming from the page itself, from the one in
 * front and from the one behind it. */
static void test_ends_of_pages(void)
{
    FOREACH_ACCESS(a)
    {
        uc_engine *uc = open_engine(a);
        const int size = a->size;
        int store, from, at;

        TEST_CASE(a->name);
        map_pages(uc);
        for (store = 0; store < 2; store++) {
            warm(uc, a, store, Data + Size);
            for (from = 3; from <= 5; from++) {
                for (at = -size; at <= size; at += a->step) {
                    OK(run(uc, a, store, Data + from * Size + 0x800));
                    TEST_CHECK(
                        access_is_right(uc, a, store, Data + 5 * Size + at));
                    TEST_MSG("%s at the end %+d, coming from page %d",
                             store ? "store" : "load", at, from);
                }
            }
        }
        OK(uc_close(uc));
    }
}

/* Addresses that find another page nearly each time, as those of a hash table
 * do: the access changes its ways after some thousands of them. */
static void test_pages_that_wander(void)
{
    FOREACH_ACCESS(a)
    {
        uc_engine *uc = open_engine(a);
        int store, i;

        TEST_CASE(a->name);
        map_pages(uc);
        for (store = 0; store < 2; store++) {
            for (i = 0; i < 8000; i++) {
                const unsigned page = 1 + random_byte() % (Pages - 2);
                /* every other one next to the end of a page */
                const unsigned at =
                    i % 2 ? random_byte() * 64 : random_byte() % (2 * a->size);
                const uint64_t address = Data + page * Size + at - a->size;

                if (!TEST_CHECK(access_is_right(uc, a, store,
                                                address - address % a->step))) {
                    TEST_MSG("%s %d at page %u %+d", store ? "store" : "load",
                             i, page, (int)at - (int)a->size);
                    break;
                }
            }
        }
        OK(uc_close(uc));
    }
}

static void count_call(uc_engine *uc, uc_mem_type type, uint64_t address,
                       int size, int64_t value, void *count)
{
    ++*(int *)count;
}

/* A page gets other memory, other rights and hooks behind the back of an
 * access that was there just now. */
static void test_pages_that_change(void)
{
    FOREACH_ACCESS(a)
    {
        const uint64_t page = Data + 4 * Size, address = page + 0x100;
        uc_engine *uc = open_engine(a);
        int store, round, calls;
        uc_hook hook;

        TEST_CASE(a->name);
        map_pages(uc);
        for (store = 0; store < 2; store++) {
            warm(uc, a, store, address);
            for (round = 0; round < 4; round++) {
                TEST_CHECK(access_is_right(uc, a, store, address));
                /* other memory */
                OK(uc_mem_unmap(uc, page, Size));
                map_page(uc, 4, round % 2 ? 4 * 5 + 2 - Pages : Pages);
                TEST_CHECK(access_is_right(uc, a, store, address));
                TEST_MSG("other memory");
                /* none */
                OK(uc_mem_unmap(uc, page, Size));
                uc_assert_err(store ? UC_ERR_WRITE_UNMAPPED
                                    : UC_ERR_READ_UNMAPPED,
                              run(uc, a, store, address));
                OK(uc_mem_map_ptr(uc, page, Size, UC_PROT_READ | UC_PROT_WRITE,
                                  page_of[4]));
                TEST_CHECK(access_is_right(uc, a, store, address));
                /* no right to it */
                OK(uc_mem_protect(uc, page, Size,
                                  store ? UC_PROT_READ : UC_PROT_WRITE));
                uc_assert_err(store ? UC_ERR_WRITE_PROT : UC_ERR_READ_PROT,
                              run(uc, a, store, address));
                OK(uc_mem_protect(uc, page, Size,
                                  UC_PROT_READ | UC_PROT_WRITE));
                TEST_CHECK(access_is_right(uc, a, store, address));
                /* somebody who watches it */
                calls = 0;
                OK(uc_hook_add(uc, &hook,
                               store ? UC_HOOK_MEM_WRITE : UC_HOOK_MEM_READ,
                               count_call, &calls, page, page + Size - 1));
                TEST_CHECK(access_is_right(uc, a, store, address));
                /* a wide one is told in parts of eight bytes */
                TEST_CHECK(calls == (a->size == 16 ? 2 : 1));
                TEST_MSG("%d calls", calls);
                OK(uc_hook_del(uc, hook));
                TEST_CHECK(access_is_right(uc, a, store, address));
                TEST_CHECK(calls == (a->size == 16 ? 2 : 1));
                /* the block is translated again */
                if (round == 2) {
                    OK(uc_ctl_flush_tb(uc));
                }
            }
        }
        OK(uc_close(uc));
    }
}

/* The page and its neighbours in turn, and accesses to two of them at once */
static void check_around(uc_engine *uc, const struct access *a, bool store,
                         int page, const char *when)
{
    static const int pages[] = {-1, 1, 0, 1, -1, 0, 0};
    /* what of the access lies in front of a border */
    const int half = a->size / 2 / a->step * a->step;
    int i;

    for (i = 0; i < LENGTH(pages); i++) {
        TEST_CHECK(access_is_right(uc, a, store,
                                   Data + (page + pages[i]) * Size + 0x100));
        TEST_MSG("%s next to page %d%+d, %s", store ? "store" : "load", page,
                 pages[i], when);
        if (half) {
            TEST_CHECK(access_is_right(uc, a, store,
                                       Data + (page + i % 2) * Size - half));
            TEST_MSG("%s at the %s of page %d, %s", store ? "store" : "load",
                     i % 2 ? "end" : "start", page, when);
        }
    }
}

/* The accesses to a page that has gone, also those that begin in front of it
 * or go on behind it. */
static void check_fails(uc_engine *uc, const struct access *a, bool store,
                        int page, uc_err error)
{
    const int half = a->size / 2 / a->step * a->step;
    const uint64_t start = Data + page * Size;

    uc_assert_err(error, run(uc, a, store, start + 0x100));
    TEST_CHECK(access_is_right(uc, a, store, start - 0x100));
    if (half) {
        uc_assert_err(error, run(uc, a, store, start - half));
        uc_assert_err(error, run(uc, a, store, start + Size - half));
    }
    TEST_CHECK(access_is_right(uc, a, store, start + Size));
    uc_assert_err(error, run(uc, a, store, start + Size - a->size));
}

/* A page in a row of neighbours changes: at its start, in the middle and at
 * its end. The others stay as they are. */
static void test_neighbours_that_change(void)
{
    static const int changed[] = {1, 4, 6};

    FOREACH_ACCESS(a)
    {
        uc_engine *uc = open_engine(a);
        int store, i, calls;
        uc_hook hook;

        TEST_CASE(a->name);
        map_row(uc);
        for (store = 0; store < 2; store++) {
            const int half = a->size / 2 / a->step * a->step;
            const uint64_t behind = Data + Pages * Size;

            /* all but the first page, and nothing is behind the last one */
            for (i = 0; i < 300; i++) {
                OK(run(uc, a, store, Data + (1 + i % (Pages - 1)) * Size));
            }
            OK(run(uc, a, store, behind - a->size));
            uc_assert_err(store ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED,
                          run(uc, a, store, behind - half));
            for (i = 0; i < 2 * LENGTH(changed); i++) {
                const int n = changed[i % LENGTH(changed)];
                const uint64_t page = Data + n * Size;

                check_around(uc, a, store, n, "at first");
                OK(uc_mem_unmap(uc, page, Size));
                map_page(uc, n, Pages + 1);
                check_around(uc, a, store, n, "elsewhere");
                OK(uc_mem_unmap(uc, page, Size));
                map_page(uc, n, n);
                check_around(uc, a, store, n, "back");
                OK(uc_mem_unmap(uc, page, Size));
                check_fails(uc, a, store, n,
                            store ? UC_ERR_WRITE_UNMAPPED
                                  : UC_ERR_READ_UNMAPPED);
                map_page(uc, n, n);
                check_around(uc, a, store, n, "mapped again");
                OK(uc_mem_protect(uc, page, Size,
                                  store ? UC_PROT_READ : UC_PROT_WRITE));
                check_fails(uc, a, store, n,
                            store ? UC_ERR_WRITE_PROT : UC_ERR_READ_PROT);
                OK(uc_mem_protect(uc, page, Size,
                                  UC_PROT_READ | UC_PROT_WRITE));
                check_around(uc, a, store, n, "permitted again");
                calls = 0;
                OK(uc_hook_add(uc, &hook,
                               store ? UC_HOOK_MEM_WRITE : UC_HOOK_MEM_READ,
                               count_call, &calls, page, page + Size - 1));
                OK(run(uc, a, store, page - 0x100));
                OK(run(uc, a, store, page + Size));
                TEST_CHECK(calls == 0);
                check_around(uc, a, store, n, "with a hook");
                /* three times on the page itself, and a part of others */
                TEST_CHECK(calls >= (a->size == 16 ? 6 : 3));
                TEST_MSG("%d calls", calls);
                OK(uc_hook_del(uc, hook));
                calls = 0;
                check_around(uc, a, store, n, "without the hook");
                TEST_CHECK(calls == 0);
            }
        }
        OK(uc_close(uc));
    }
}

/* The memory of a walk: a page has the part of the host's that follows that of
 * the page in front of it, a spare one, or nothing. */
typedef struct Ground {
    uc_engine *uc;
    bool read_only[Pages];
    int spare[Pages]; /* its number, or -1 */
} Ground;

static uint8_t *ground_at(uint64_t address)
{
    const uint64_t n = (address - Data) / Size;

    return n < Pages && page_of[n] ? page_of[n] + address % Size : NULL;
}

static void change_ground(Ground *g)
{
    const int n = random_byte() % Pages, spare = random_byte() % 4;
    int i;

    switch (random_byte() % 6) {
    case 0:
        OK(uc_ctl_flush_tlb(g->uc));
        return;
    case 1:
        if (page_of[n]) {
            g->read_only[n] = !g->read_only[n];
            OK(uc_mem_protect(g->uc, Data + n * Size, Size,
                              g->read_only[n] ? UC_PROT_READ
                                              : UC_PROT_READ | UC_PROT_WRITE));
        }
        return;
    }
    if (page_of[n]) {
        OK(uc_mem_unmap(g->uc, Data + n * Size, Size));
        page_of[n] = NULL;
    }
    g->spare[n] = -1;
    g->read_only[n] = false;
    if (random_byte() % 4 == 0) {
        return;
    }
    if (random_byte() % 2) {
        for (i = 0; i < Pages && g->spare[i] != spare; i++) {}
        if (i == Pages) {
            g->spare[n] = spare;
        }
    }
    map_page(g->uc, n, g->spare[n] < 0 ? n : Pages + g->spare[n]);
}

/* One access, which is right or fails, as the ground is */
static bool step_is_right(const Ground *g, const struct access *a, bool store,
                          uint64_t address)
{
    uint8_t want[16], got[16], around[16 + 2 * Around];
    const unsigned whole = a->size + 2 * Around;
    bool good = true;
    unsigned i;

    for (i = 0; i < a->size; i++) {
        const uint64_t n = (address + i - Data) / Size;

        good &= n < Pages && page_of[n] && !(store && g->read_only[n]);
    }
    fill(want, a->size);
    fill(around, whole);
    if (!store) {
        memcpy(around + Around, want, a->size);
    }
    for (i = 0; i < whole; i++) {
        uint8_t *byte = ground_at(address - Around + i);

        if (byte) {
            *byte = around[i];
        }
    }
    if (store) {
        put_value(g->uc, a, want);
    }
    if ((run(g->uc, a, store, address) == UC_ERR_OK) != good) {
        return false;
    }
    if (!good) {
        return true;
    }
    if (store) {
        memcpy(around + Around, want, a->size);
    } else {
        get_value(g->uc, a, got);
        if (memcmp(got, want, a->size)) {
            return false;
        }
    }
    for (i = 0; i < whole; i++) {
        const uint8_t *byte = ground_at(address - Around + i);

        if (byte && *byte != around[i]) {
            return false;
        }
    }
    return true;
}

/* Up and down over pages that come and go. A load and a store go together: what
 * one of them brings into the address cache, the other one may find. */
static void test_walks(void)
{
    enum { Step = 0x1000, Steps = Pages * Size / Step };
    Ground g;

    FOREACH_ACCESS(a)
    {
        int at = 0, way = 1, turn, n;

        g.uc = open_engine(a);
        map_row(g.uc);
        for (n = 0; n < Pages; n++) {
            g.spare[n] = -1;
            g.read_only[n] = false;
        }
        warm(g.uc, a, false, Data);
        warm(g.uc, a, true, Data);
        for (turn = 0; turn < 3000; turn++) {
            const unsigned kind = random_byte();
            const bool store = kind & 1;
            /* the start of a page, its end, or anywhere */
            int offset = kind & 6 ? kind >> 4 : kind << 4;
            uint64_t address;

            if (random_byte() % 16 == 0) {
                way = -way;
            }
            if (random_byte() % 24 == 0) {
                change_ground(&g);
            }
            if (random_byte() % 3 == 0) {
                at = (at + way + Steps) % Steps;
            }
            if ((kind & 6) == 2) {
                offset -= 0x10 + a->size;
            }
            address = Data + (uint64_t)at * Step + offset;
            address -= address % a->step;
            if (!TEST_CHECK(step_is_right(&g, a, store, address))) {
                TEST_MSG("%s, %s %d at %" PRIx64, a->name,
                         store ? "store" : "load", turn, address);
                break;
            }
        }
        OK(uc_close(g.uc));
    }
}

/* A snapshot gets hold of pages that stores remember. */
static void test_neighbours_in_a_snapshot(void)
{
    static uint8_t bytes[6 * Size], held[sizeof(bytes)], now[sizeof(bytes)];

    FOREACH_ACCESS(a)
    {
        uc_engine *uc = open_engine(a);
        const int half = a->size / 2 / a->step * a->step;
        uc_context *context;
        uint8_t value[16];
        int round, i;

        TEST_CASE(a->name);
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_mem_map(uc, Data, sizeof(bytes), UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_context_alloc(uc, &context));
        memset(bytes, 0, sizeof(bytes));
        for (round = 0; round < 3; round++) {
            for (i = 0; i < 400; i++) {
                /* on every page, at every other turn next to its end */
                const int at = (i % 6) * Size + (i % 4 < 2 ? Size - half : 16);

                if (at + a->size > sizeof(bytes)) {
                    continue;
                }
                fill(value, a->size);
                put_value(uc, a, value);
                OK(run(uc, a, true, Data + at));
                memcpy(bytes + at, value, a->size);
                if (i == 300) {
                    OK(uc_context_save(uc, context));
                    memcpy(held, bytes, sizeof(bytes));
                }
            }
            OK(uc_mem_read(uc, Data, now, sizeof(now)));
            TEST_CHECK(memcmp(now, bytes, sizeof(now)) == 0);
            TEST_MSG("round %d: what was stored behind the snapshot", round);
            OK(uc_context_restore(uc, context));
            memcpy(bytes, held, sizeof(bytes));
            OK(uc_mem_read(uc, Data, now, sizeof(now)));
            TEST_CHECK(memcmp(now, bytes, sizeof(now)) == 0);
            TEST_MSG("round %d: what the snapshot holds", round);
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

typedef struct Engine {
    uc_engine *uc;
    uint64_t next; /* where the next piece of code goes */
} Engine;

/* Code that is translated, not interpreted, as it ends at an exit. */
static void x86_open(Engine *e)
{
    uint64_t exits[1] = {Code + Size - 1};

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &e->uc));
    OK(uc_mem_map(e->uc, Code, Size, UC_PROT_ALL));
    OK(uc_ctl_exits_enable(e->uc));
    OK(uc_ctl_set_exits(e->uc, exits, 1));
    e->next = Code;
}

/* Returns the address of the code, behind which a jump goes to the exit. */
static uint64_t x86_code(Engine *e, const char *code, size_t size)
{
    const uint64_t at = e->next;
    uint8_t jump[5] = {0xe9};
    const uint32_t distance = Code + Size - 1 - (at + size + 5);
    int i;

    for (i = 0; i < 4; i++) {
        jump[1 + i] = distance >> 8 * i;
    }
    OK(uc_mem_write(e->uc, at, code, size));
    OK(uc_mem_write(e->uc, at + size, jump, sizeof(jump)));
    e->next += 0x100;
    return at;
}

static uint64_t x86_run(const Engine *e, uint64_t code, int reg, uint64_t value)
{
    uint64_t rax = 0;

    OK(uc_reg_write(e->uc, reg, &value));
    OK(uc_emu_start(e->uc, code, 0, 0, 0));
    OK(uc_reg_read(e->uc, UC_X86_REG_RAX, &rax));
    return rax;
}

/* A page that a store knows gets code that runs, and it is one of its row. The
 * next store there has to end this code. */
static void test_x86_code_on_a_page_of_stores(void)
{
    const uint64_t page = 0x202000;
    const uint32_t jump = LEINT32((uint32_t)(Code + Size - 1 - (page + 10)));
    uint64_t store, value, both;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    store = x86_code(&e, "\x89\x0f", 2); /* mov [rdi], ecx */
    OK(uc_mem_map(e.uc, page - 0x2000, 0x6000, UC_PROT_ALL));
    /* mov eax, 0; jmp Code + Size - 1 */
    OK(uc_mem_write(e.uc, page, "\xb8\x00\x00\x00\x00\xe9", 6));
    OK(uc_mem_write(e.uc, page + 6, &jump, sizeof(jump)));
    for (value = 1; value < 8; value++) {
        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &value));
        x86_run(&e, store, UC_X86_REG_RDI, page + 0x800);
        x86_run(&e, store, UC_X86_REG_RDI, page + 1);
        TEST_CHECK(x86_run(&e, page, UC_X86_REG_RDI, 0) == value);
        TEST_CHECK(x86_run(&e, page, UC_X86_REG_RDI, 0) == value);
        x86_run(&e, store, UC_X86_REG_RDI, page - 0x1800);
        x86_run(&e, store, UC_X86_REG_RDI, page + 0x1800);
        x86_run(&e, store, UC_X86_REG_RDI, page + 0x2800);
        /* the last two bytes of the page in front, and two of the code */
        both = (value + 0x40) << 24 | 0xb80000;
        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &both));
        x86_run(&e, store, UC_X86_REG_RDI, page - 2);
        TEST_CHECK(x86_run(&e, page, UC_X86_REG_RDI, 0) == value + 0x40);
    }
    OK(uc_close(e.uc));
}

/* The data TLB can be filled before the first translation or refilled
 * while that translation is still cached. The very first guest store
 * must invalidate it in either order. */
static void test_x86_first_store_to_code(void)
{
    const uint64_t value = 0x12345678;
    const uint64_t page = 0x202000;
    unsigned i;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (i = 0; i < 4; ++i) {
        const bool warm = i & 1;
        const bool request = i & 2;
        uint64_t load, store;
        Engine e;

        x86_open(&e);
        load = x86_code(&e, "\x8b\x07", 2);  /* mov eax, [rdi] */
        store = x86_code(&e, "\x89\x0f", 2); /* mov [rdi], ecx */
        OK(uc_mem_map(e.uc, page, Size, UC_PROT_ALL));
        e.next = page;
        x86_code(&e, "\xb8\x00\x00\x00\x00", 5); /* mov eax, 0 */

        if (warm) {
            TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page + 1) == 0);
        }
        if (request) {
            uc_tb tb;

            OK(uc_ctl_request_cache(e.uc, page, &tb));
        } else {
            TEST_CHECK(x86_run(&e, page, UC_X86_REG_RDI, 0) == 0);
        }
        if (!warm) {
            OK(uc_ctl_flush_tlb(e.uc));
        }
        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &value));
        x86_run(&e, store, UC_X86_REG_RDI, page + 1);
        TEST_CHECK(x86_run(&e, page, UC_X86_REG_RDI, 0) == value);
        TEST_MSG("warm %u, cache request %u", (unsigned)warm,
                 (unsigned)request);
        OK(uc_close(e.uc));
    }
}

enum {
    Tables = 0x200000,
    Table = Tables + 0x3000, /* of the first 2 MB */
    Row = 0x300000,          /* eight pages of memory */
    Elsewhere = Row + 0x10000
};

static void set_page(uc_engine *uc, uint64_t page, uint64_t entry)
{
    entry = LEINT64(entry);
    OK(uc_mem_write(uc, Table + (page >> 12) * 8, &entry, 8));
}

static void x86_paging(Engine *e)
{
    const uint64_t cr0 = 0x80010033, cr3 = Tables, cr4 = 0x620;
    uint64_t entry;
    int i;

    OK(uc_mem_map(e->uc, Tables, 0x4000, UC_PROT_READ | UC_PROT_WRITE));
    for (i = 0; i < 3; i++) {
        entry = LEINT64((Tables + 0x1000 * (i + 1)) | 7);
        OK(uc_mem_write(e->uc, Tables + 0x1000 * i, &entry, 8));
    }
    for (i = 0; i < 0x200; i++) {
        set_page(e->uc, (uint64_t)i << 12, (uint64_t)i << 12 | 7);
    }
    OK(uc_reg_write(e->uc, UC_X86_REG_CR4, &cr4));
    OK(uc_reg_write(e->uc, UC_X86_REG_CR3, &cr3));
    OK(uc_reg_write(e->uc, UC_X86_REG_CR0, &cr0));
}

/* A page gets another translation in the page tables, with more rights, and
 * nothing is flushed. The store that the old one did not allow brings the new
 * one, and a load must see what it has stored. Then the page gets its old
 * translation back, by INVLPG. In some rounds the page loses its slot of the
 * address cache to another one before, and the slot is empty when it comes
 * back. At the end it has lost its slot when INVLPG comes. */
static void test_x86_page_tables(void)
{
    enum { One = Row, Two = Row + 0x1000 };
    enum { Kept, Flushed, Refused, Grown, Ways };
    /* This many pages have slots of their own at first. */
    enum { Slots = 256, Distance = Slots << 12, Nowhere = 0x700000 };
    const uint64_t page = 0x5000, flags = 0x7; /* present, writable, user */
    const uint64_t away = page + Distance, others = 0x9000;
    uint64_t load, load2, store, flush, value;
    int round, i;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    load = x86_code(&e, "\x8b\x07", 2);      /* mov eax, [rdi] */
    load2 = x86_code(&e, "\x8b\x06", 2);     /* mov eax, [rsi] */
    store = x86_code(&e, "\x89\x0f", 2);     /* mov [rdi], ecx */
    flush = x86_code(&e, "\x0f\x01\x3f", 3); /* invlpg [rdi] */
    OK(uc_mem_map(e.uc, Row, 0x2000, UC_PROT_READ | UC_PROT_WRITE));
    x86_paging(&e);

    for (round = 1; round < 4 * Ways; round++) {
        const uint64_t first = round % 2 ? Two : One;
        const uint64_t second = round % 2 ? One : Two;
        uint32_t bytes = LEINT32(0x100 + round);

        OK(uc_mem_write(e.uc, first, &bytes, 4));
        bytes = LEINT32(0x200 + round);
        OK(uc_mem_write(e.uc, second, &bytes, 4));
        /* the first page, read only; the last round has used the other one */
        set_page(e.uc, page, first | (flags & ~2));
        set_page(e.uc, away, (round % Ways == Refused ? Nowhere : One) | flags);
        set_page(e.uc, others, One | flags);
        set_page(e.uc, others + Distance, Two | flags);
        OK(uc_ctl_flush_tlb(e.uc));
        /* The first one brings the translation, the others remember it. */
        for (i = 0; i < 3; i++) {
            TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) ==
                       0x100 + round);
        }
        switch (round % Ways) {
        case Flushed:
            x86_run(&e, load2, UC_X86_REG_RSI, away);
            x86_run(&e, flush, UC_X86_REG_RDI, away);
            break;
        case Refused:
            OK(uc_reg_write(e.uc, UC_X86_REG_RSI, &away));
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(e.uc, load2, 0, 0, 0));
            break;
        case Grown:
            x86_run(&e, load2, UC_X86_REG_RSI, away);
            for (i = 0; i < 8 * Slots; i++) {
                x86_run(&e, load2, UC_X86_REG_RSI, others + i % 2 * Distance);
            }
            break;
        }
        /* the second one */
        set_page(e.uc, page, second | flags);
        value = 0x300 + round;
        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &value));
        x86_run(&e, store, UC_X86_REG_RDI, page);
        OK(uc_mem_read(e.uc, second, &bytes, 4));
        TEST_CHECK(LEINT32(bytes) == 0x300 + round);
        for (i = 0; i < 3; i++) {
            TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) ==
                       0x300 + round);
        }
        set_page(e.uc, page, first | flags);
        x86_run(&e, flush, UC_X86_REG_RDI, page);
        TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) == 0x100 + round);
        x86_run(&e, store, UC_X86_REG_RDI, page);
        OK(uc_mem_read(e.uc, first, &bytes, 4));
        TEST_CHECK(LEINT32(bytes) == 0x300 + round);
        /* once more, when another page has taken its slot */
        set_page(e.uc, away, One | flags);
        bytes = LEINT32(0x400 + round);
        OK(uc_mem_write(e.uc, second, &bytes, 4));
        for (i = 0; i < 3; i++) {
            x86_run(&e, store, UC_X86_REG_RDI, page);
            TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) ==
                       0x300 + round);
        }
        x86_run(&e, load2, UC_X86_REG_RSI, away);
        set_page(e.uc, page, second | flags);
        x86_run(&e, flush, UC_X86_REG_RDI, page);
        TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) == 0x400 + round);
        x86_run(&e, store, UC_X86_REG_RDI, page);
        OK(uc_mem_read(e.uc, second, &bytes, 4));
        TEST_CHECK(LEINT32(bytes) == 0x300 + round);
        /* This is what the flush of the next round has to end. */
        TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) == 0x300 + round);
    }
    OK(uc_close(e.uc));
}

/* A page comes into an address cache that others have left. What remembers its
 * neighbour takes it in as well: the page, but nothing that is behind it, and
 * only until the page is flushed. */
static void test_x86_neighbours_that_come(void)
{
    enum { One = Row, Two = Row + 0x1000, Other = Row + 0x4000 };
    const uint64_t page = 0x5000, next = page + 0x1000, third = 0x9000;
    const uint64_t flags = 0x7; /* present, writable, user */
    uint64_t load, load2, whole, flush;
    int round, i;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    load = x86_code(&e, "\x8b\x07", 2);      /* mov eax, [rdi] */
    load2 = x86_code(&e, "\x8b\x06", 2);     /* mov eax, [rsi] */
    whole = x86_code(&e, "\xd9\x26", 2);     /* fldenv [rsi] */
    flush = x86_code(&e, "\x0f\x01\x3f", 3); /* invlpg [rdi] */
    OK(uc_mem_map(e.uc, Row, 0x8000, UC_PROT_READ | UC_PROT_WRITE));
    x86_paging(&e);
    for (i = 0; i < 0x8000; i += 4) {
        const uint32_t bytes = 0x01010101 * (1 + (i >> 12));

        OK(uc_mem_write(e.uc, Row + i, &bytes, 4));
    }
    set_page(e.uc, page, One | flags);
    set_page(e.uc, third, One | flags);

    for (round = 0; round < 4; round++) {
        /* The page behind is remembered, and gets other memory. Then its
         * neighbour comes. */
        set_page(e.uc, next, Two | flags);
        OK(uc_ctl_flush_tlb(e.uc));
        for (i = 0; i < 3; i++) {
            TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, next) == 0x02020202);
        }
        set_page(e.uc, next, Other | flags);
        x86_run(&e, flush, UC_X86_REG_RDI, next);
        TEST_CHECK(x86_run(&e, load2, UC_X86_REG_RSI, page) == 0x01010101);
        TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, next - 2) == 0x05050101);
        TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) == 0x01010101);
        TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, next) == 0x05050505);

        /* The page in front is, and the one behind comes without being
         * remembered by itself. */
        set_page(e.uc, next, Two | flags);
        OK(uc_ctl_flush_tlb(e.uc));
        for (i = 0; i < 3; i++) {
            TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) == 0x01010101);
        }
        x86_run(&e, load2, UC_X86_REG_RSI, third);
        x86_run(&e, flush, UC_X86_REG_RDI, third);
        x86_run(&e, whole, UC_X86_REG_RSI, next);
        if (round % 2) {
            TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, next) == 0x02020202);
        }
        set_page(e.uc, next, Other | flags);
        x86_run(&e, flush, UC_X86_REG_RDI, next);
        TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, next) == 0x05050505);
        TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, next - 2) == 0x05050101);
    }
    OK(uc_close(e.uc));
}

/* A page that has been remembered loses its slot of the address cache to
 * others, more of them than are kept beside it, and comes back there with
 * another translation. Nothing has been flushed; but as soon as one access has
 * the new translation, all have it. */
static void test_x86_pages_that_come_back(void)
{
    enum { Alone, Behind, Neighbour, Swapped, Elsewhere, Written, Both, Ways };
    enum { First = Row + 0x3000, Second = Row + 0x6000 };
    /* What the tables map is there again and again at this distance. */
    const uint64_t again = 0x200000, page = 0x8000;
    const uint64_t flags = 0x7; /* present, writable, user */
    const uint64_t table = LEINT64(Table | flags);
    uint64_t load, load2, store, whole, value;
    int round, i;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    load = x86_code(&e, "\x8b\x07", 2);  /* mov eax, [rdi] */
    load2 = x86_code(&e, "\x8b\x06", 2); /* mov eax, [rsi] */
    store = x86_code(&e, "\x89\x0f", 2); /* mov [rdi], ecx */
    whole = x86_code(&e, "\xd9\x26", 2); /* fldenv [rsi] */
    OK(uc_mem_map(e.uc, Row, 0x8000, UC_PROT_READ | UC_PROT_WRITE));
    x86_paging(&e);
    for (i = 1; i < 16; i++) {
        OK(uc_mem_write(e.uc, Table - 0x1000 + 8 * i, &table, 8));
    }
    for (i = 1; i < 4; i++) {
        set_page(e.uc, page - i * 0x1000, (First - i * 0x1000) | flags);
    }

    for (round = 0; round < 4 * Ways; round++) {
        uint32_t bytes = LEINT32(0x100 + round);

        OK(uc_mem_write(e.uc, First, &bytes, 4));
        bytes = LEINT32(0x200 + round);
        OK(uc_mem_write(e.uc, Second, &bytes, 4));
        set_page(e.uc, page, First | flags);
        OK(uc_ctl_flush_tlb(e.uc));
        value = 0x100 + round;
        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &value));
        switch (round % Ways) {
        case Behind:
            /* The one who goes through these pages gets the next one, too. */
            for (i = 0; i < 6; i++) {
                x86_run(&e, load, UC_X86_REG_RDI, page - (3 - i / 2) * 0x1000);
                x86_run(&e, store, UC_X86_REG_RDI, page - (3 - i / 2) * 0x1000);
            }
            x86_run(&e, load, UC_X86_REG_RDI, page);
            break;
        case Neighbour:
        case Both:
            /* It is there already, and is found beside another one. */
            for (i = 0; i < 4; i++) {
                x86_run(&e, load2, UC_X86_REG_RSI, page - i * 0x1000);
            }
            for (i = 0; i < 8; i++) {
                value = page - (i % 2 ? 1 : 3) * 0x1000;
                x86_run(&e, load, UC_X86_REG_RDI, value);
                x86_run(&e, store, UC_X86_REG_RDI, value);
            }
            if (round % Ways == Both) {
                x86_run(&e, store, UC_X86_REG_RDI, page);
            }
            break;
        case Written:
            /* Its entry was for loads only, and a store gets it another one. */
            for (i = 0; i < 3; i++) {
                x86_run(&e, load, UC_X86_REG_RDI, page);
            }
            x86_run(&e, store, UC_X86_REG_RDI, page);
            break;
        default:
            x86_run(&e, load2, UC_X86_REG_RSI, page + again);
            for (i = 0; i < 3; i++) {
                TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) ==
                           0x100 + round);
                x86_run(&e, store, UC_X86_REG_RDI, page);
            }
            if (round % Ways != Alone) {
                /* The other one gets the slot back. */
                x86_run(&e, load2, UC_X86_REG_RSI, page + again);
            }
            break;
        }
        for (i = 1; i < 16; i++) {
            value = page + i * again;
            if (round % Ways == Elsewhere) {
                /* This does not touch the slot of the page. */
                value -= 0x1000;
            }
            x86_run(&e, load2, UC_X86_REG_RSI, value);
        }
        set_page(e.uc, page, Second | flags);
        /* This access asks nobody but the address cache. */
        x86_run(&e, whole, UC_X86_REG_RSI, page);
        TEST_CHECK(x86_run(&e, load2, UC_X86_REG_RSI, page) == 0x200 + round);
        TEST_CHECK(x86_run(&e, load, UC_X86_REG_RDI, page) == 0x200 + round);
        TEST_MSG("round %d: an old translation for a load", round);
        value = 0x300 + round;
        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &value));
        x86_run(&e, store, UC_X86_REG_RDI, page);
        OK(uc_mem_read(e.uc, Second, &bytes, 4));
        TEST_CHECK(LEINT32(bytes) == 0x300 + round);
        TEST_MSG("round %d: an old translation for a store", round);
        OK(uc_mem_read(e.uc, First, &bytes, 4));
        TEST_CHECK(LEINT32(bytes) == 0x100 + round);
    }
    OK(uc_close(e.uc));
}

/* The last page of the address space and the first one are no neighbours,
 * though their memory is: what remembers one of them does not get the other as
 * well, and whatever is behind it. */
static void test_x86_last_and_first_page(void)
{
    const uint64_t last = ~(uint64_t)0xfff, other = 0x5000;
    static const uint8_t names[] = {0x07, 0x06}; /* [rdi], [rsi] */
    static const int bases[] = {UC_X86_REG_RDI, UC_X86_REG_RSI};
    uint8_t *bytes = host_page(0);
    uint64_t code[2], flush, address;
    int first, i, k;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (i = 0; i < 3 * 0x1000; i++) {
        bytes[i] = i >> 12;
    }
    for (first = 0; first < 2; first++) {
        x86_open(&e);
        for (i = 0; i < 2; i++) {
            const char load[] = {(char)0x8b, (char)names[i]};

            code[i] = x86_code(&e, load, 2); /* mov eax, [...] */
        }
        flush = x86_code(&e, "\x0f\x01\x3f", 3); /* invlpg [rdi] */
        /* The processor's own translation has no such addresses. */
        OK(uc_ctl_tlb_mode(e.uc, UC_TLB_VIRTUAL));
        OK(uc_mem_map_ptr(e.uc, last, 0x1000, UC_PROT_READ, bytes));
        OK(uc_mem_map_ptr(e.uc, 0, 0x1000, UC_PROT_READ, bytes + 0x1000));
        OK(uc_mem_map(e.uc, other, 0x3000, UC_PROT_READ));
        /* RDI goes through some pages, and will be offered the next one. */
        for (i = 0; i < 6; i++) {
            x86_run(&e, code[0], bases[0], other + i / 2 * 0x1000);
        }
        /* one page by RDI, and the other one by RSI once a third one has left
         * the address cache */
        for (k = 0; k < 8; k++) {
            for (i = 0; i < 2; i++) {
                address = (i ^ first ? last : 0) + 4 * k;
                TEST_CHECK(x86_run(&e, code[i], bases[i], address) ==
                           (i ^ first ? 0 : 0x01010101));
                if (k == 2 && !i) {
                    x86_run(&e, code[1], bases[1], other);
                    x86_run(&e, flush, UC_X86_REG_RDI, other);
                }
                if (k < 3 && !i) {
                    break;
                }
            }
        }
        for (i = 0; i < 2; i++) {
            address = 0x1000;
            OK(uc_reg_write(e.uc, bases[i], &address));
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(e.uc, code[i], 0, 0, 0));
            address = last - 0x1000;
            OK(uc_reg_write(e.uc, bases[i], &address));
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(e.uc, code[i], 0, 0, 0));
        }
        OK(uc_close(e.uc));
    }
}

static const int regs[] = {UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX,
                           UC_X86_REG_RBP, UC_X86_REG_RSI, UC_X86_REG_RDI,
                           UC_X86_REG_R8,  UC_X86_REG_R9,  UC_X86_REG_R10,
                           UC_X86_REG_R11, UC_X86_REG_R12, UC_X86_REG_R13,
                           UC_X86_REG_R14, UC_X86_REG_R15};
static const int numbers[] = {1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

/* Eight pages in a row, seven of which were only passed by once. One of them
 * changes, the ones on its shorter side are used, and then it is. */
static void test_x86_rows_that_change(void)
{
    enum { First = 0x100000, Last = First + 7 * 0x1000 };
    enum { Invlpg, Refill, Written, Ways };
    uint64_t load, store, flush, page, value;
    uint8_t code[10] = {0xb8, 0, 0, 0, 0, 0xe9};
    int way, n, i;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    load = x86_code(&e, "\x8b\x07", 2);      /* mov eax, [rdi] */
    store = x86_code(&e, "\x89\x0f", 2);     /* mov [rdi], ecx */
    flush = x86_code(&e, "\x0f\x01\x3f", 3); /* invlpg [rdi] */
    OK(uc_mem_map(e.uc, Row, 0x20000, UC_PROT_ALL));
    x86_paging(&e);
    for (way = 0; way < Ways; way++) {
        const uint64_t use = way == Written ? store : load;

        TEST_CASE_("way %d", way);
        for (n = 0; n < 8; n++) {
            /* the pages on the shorter side of the changed one */
            const int from = n < 4 ? 0 : n + 1, to = n < 4 ? n : 8;

            page = First + n * 0x1000;
            for (i = 0; i < 8; i++) {
                uint32_t number = LEINT32(0x100 + i);

                OK(uc_mem_write(e.uc, Row + i * 0x1000, &number, 4));
                number = LEINT32(0x200 + i);
                OK(uc_mem_write(e.uc, Elsewhere + i * 0x1000, &number, 4));
                set_page(e.uc, First + i * 0x1000,
                         (Row + i * 0x1000) | (way == Refill ? 5 : 7));
            }
            OK(uc_ctl_flush_tlb(e.uc));
            value = 0x55;
            OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &value));
            /* once for the TLB, and then two times on the last pages */
            for (i = 0; i < 12; i++) {
                x86_run(&e, use, UC_X86_REG_RDI,
                        (i < 8 ? First + i * 0x1000 : Last - i % 2 * 0x1000) +
                            0x800);
            }
            switch (way) {
            case Invlpg:
                set_page(e.uc, page, (Elsewhere + n * 0x1000) | 7);
                x86_run(&e, flush, UC_X86_REG_RDI, page);
                break;
            case Refill:
                /* The store looks for a right that the TLB does not know. */
                set_page(e.uc, page, (Elsewhere + n * 0x1000) | 7);
                x86_run(&e, store, UC_X86_REG_RDI, page + 0x900);
                break;
            case Written: {
                /* mov eax, 0x100; jmp Code + Size - 1 */
                const uint32_t imm = LEINT32(0x100);
                const uint32_t jump =
                    LEINT32((uint32_t)(Code + Size - 1 - (page + 10)));

                memcpy(code + 1, &imm, 4);
                memcpy(code + 6, &jump, 4);
                OK(uc_mem_write(e.uc, Row + n * 0x1000, code, sizeof(code)));
                TEST_CHECK(x86_run(&e, page, UC_X86_REG_RDI, 0) == 0x100);
                break;
            }
            }
            for (i = from; i < to; i++) {
                value = x86_run(&e, use, UC_X86_REG_RDI, First + i * 0x1000);
                TEST_CHECK(way == Written || value == 0x100 + i);
                TEST_MSG("page %d next to page %d: %x", i, n, (unsigned)value);
            }
            if (way == Written) {
                x86_run(&e, store, UC_X86_REG_RDI, page + 1);
                value = x86_run(&e, page, UC_X86_REG_RDI, 0);
                TEST_CHECK(value == 0x55);
            } else {
                value = x86_run(&e, load, UC_X86_REG_RDI, page);
                TEST_CHECK(value == 0x200 + n);
            }
            TEST_MSG("page %d: %x", n, (unsigned)value);
        }
    }
    OK(uc_close(e.uc));
}

/* More pairs of registers than there are places to remember pages in, with
 * the first page of the address space among the pages. */
static void test_x86_many_registers(void)
{
    const int count = LENGTH(regs);
    uint64_t values[LENGTH(regs)];
    uint64_t codes[LENGTH(regs)][LENGTH(regs)];
    int base, index, round, i;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    OK(uc_mem_unmap(e.uc, Code, Size));
    OK(uc_mem_map(e.uc, Code, 0x10000, UC_PROT_ALL));
    OK(uc_mem_map(e.uc, 0, Code, UC_PROT_READ));
    for (i = 0; i < Code / 4; i++) {
        const uint32_t word = LEINT32(i);

        OK(uc_mem_write(e.uc, 4 * i, &word, 4));
    }
    for (base = 0; base < count; base++) {
        for (index = 0; index < count; index++) {
            /* mov eax, [base + index + 4] */
            const int b = numbers[base], x = numbers[index];
            const uint8_t code[] = {0x40 | (x >> 3) << 1 | b >> 3, 0x8b, 0x44,
                                    (x & 7) << 3 | (b & 7), 4};

            codes[base][index] = e.next;
            OK(uc_mem_write(e.uc, e.next, code, sizeof(code)));
            e.next += sizeof(code);
        }
    }
    for (round = 0; round < 6; round++) {
        for (i = 0; i < count; i++) {
            values[i] = ((i * 5 + round) % 8) * 0x1000 / 2 + 8 * i;
            OK(uc_reg_write(e.uc, regs[i], &values[i]));
        }
        for (base = 0; base < count; base++) {
            for (index = 0; index < count; index++) {
                const uint64_t at = codes[base][index];
                const uint64_t want = values[base] + values[index] + 4;
                uint64_t exits[1] = {at + 5}, rax = 0;

                OK(uc_ctl_set_exits(e.uc, exits, 1));
                OK(uc_emu_start(e.uc, at, 0, 0, 0));
                OK(uc_reg_read(e.uc, UC_X86_REG_RAX, &rax));
                TEST_CHECK(rax == want / 4);
                TEST_MSG("round %d, registers %d and %d: %x, not %x", round,
                         numbers[base], numbers[index], (unsigned)rax,
                         (unsigned)want / 4);
            }
        }
        if (round % 2) {
            OK(uc_ctl_flush_tlb(e.uc));
        }
    }
    OK(uc_close(e.uc));
}

/* So many that also those of wide accesses share the places of narrow ones,
 * which have more room on a page. */
static void test_x86_wide_among_narrow(void)
{
    const uint64_t address = Data + 5 * Size - 8;
    const int count = LENGTH(regs);
    uint64_t got[2] = {0, 0}, want[2];
    uint64_t codes[2][LENGTH(regs)][LENGTH(regs)];
    int turn, base, index, i;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    map_pages(e.uc);
    for (i = 0; i < 16; i++) {
        *host(address + i) = ((uint8_t *)want)[i] = random_byte();
    }
    want[0] = LEINT64(want[0]);
    want[1] = LEINT64(want[1]);
    for (i = 0; i < 2 * count * count; i++) {
        /* mov rax, [base + index + 4] or movups xmm0, [base + index + 4] */
        const int b = numbers[i / count % count], x = numbers[i % count];
        const uint8_t narrow[] = {0x48 | (x >> 3) << 1 | b >> 3, 0x8b, 0x44,
                                  (x & 7) << 3 | (b & 7), 4};
        const uint8_t wide[] = {0x40 | (x >> 3) << 1 | b >> 3, 0x0f, 0x10, 0x44,
                                (x & 7) << 3 | (b & 7),        4};

        codes[i / (count * count)][i / count % count][i % count] =
            Code + 16 * i;
        OK(uc_mem_write(e.uc, Code + 16 * i, i < count * count ? narrow : wide,
                        i < count * count ? sizeof(narrow) : sizeof(wide)));
    }
    for (turn = 0; turn < 6; turn++) {
        const int wide = turn % 2;

        for (i = 0; i < count * count; i++) {
            uint64_t exits[1], value;

            base = i / count;
            index = i % count;
            if (base == index) {
                continue;
            }
            exits[0] = codes[wide][base][index] + 5 + wide;
            OK(uc_ctl_set_exits(e.uc, exits, 1));
            value = address - 0x34;
            OK(uc_reg_write(e.uc, regs[base], &value));
            value = 0x30;
            OK(uc_reg_write(e.uc, regs[index], &value));
            OK(uc_emu_start(e.uc, codes[wide][base][index], 0, 0, 0));
            OK(uc_reg_read(e.uc, wide ? UC_X86_REG_XMM0 : UC_X86_REG_RAX, got));
            TEST_CHECK(memcmp(got, want, wide ? 16 : 8) == 0);
            TEST_MSG("%s access %d by registers %d and %d",
                     wide ? "wide" : "narrow", turn, numbers[base],
                     numbers[index]);
        }
    }
    OK(uc_close(e.uc));
}

/* Compare and exchange: many values are alive at each of these accesses, of
 * which most go to another page than the one before, and some to two. */
static void test_x86_compare_and_exchange(void)
{
    enum { Turns = 20000, Words = 0x10000 / 8, At = 0x200000 };
    static const char loop[] =
        "\x49\x0f\xaf\xf0"             /* imul rsi, r8 */
        "\x4c\x01\xce"                 /* add rsi, r9 */
        "\x48\x89\xf7"                 /* mov rdi, rsi */
        "\x48\xc1\xef\x2f"             /* shr rdi, 47 */
        "\x81\xe7\xf8\xff\x00\x00"     /* and edi, 0xfff8 */
        "\x49\x8b\x04\x3a"             /* mov rax, [r10 + rdi] */
        "\x48\x89\xf2"                 /* mov rdx, rsi */
        "\x48\xc1\xea\x21"             /* shr rdx, 33 */
        "\x83\xe2\x01"                 /* and edx, 1 */
        "\x48\x01\xd0"                 /* add rax, rdx */
        "\xf0\x49\x0f\xb1\x0c\x3a"     /* lock cmpxchg [r10 + rdi], rcx */
        "\x48\x8d\x4c\x01\x03"         /* lea rcx, [rcx + rax + 3] */
        "\xf0\x41\x0f\xc7\x4c\x3a\x04" /* lock cmpxchg8b [r10 + rdi + 4] */
        "\x49\x11\xd3"                 /* adc r11, rdx */
        "\xff\xcb"                     /* dec ebx */
        "\x75\xc2" /* jne loop */;
    static uint64_t all[Words + 1], want[LENGTH(all)];
    const uint64_t exits[1] = {Code + sizeof(loop) - 1};
    const uint64_t r8 = 0x5851f42d4c957f2d, r9 = 0x14057b7ef767814f, r10 = At;
    uint64_t rax = 0, rcx = 1, rdx, rsi = 1, r11 = 0, got;
    int round, left, i;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    for (i = 0; i < LENGTH(all); i++) {
        want[i] = LEINT64(i * UINT64_C(0x9e3779b97f4a7c15));
    }
    OK(uc_mem_map(e.uc, At, 0x20000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(e.uc, At, want, sizeof(want)));
    OK(uc_mem_write(e.uc, Code, loop, sizeof(loop) - 1));
    OK(uc_ctl_set_exits(e.uc, exits, 1));
    OK(uc_reg_write(e.uc, UC_X86_REG_R8, &r8));
    OK(uc_reg_write(e.uc, UC_X86_REG_R9, &r9));
    OK(uc_reg_write(e.uc, UC_X86_REG_R10, &r10));
    OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &rcx));
    OK(uc_reg_write(e.uc, UC_X86_REG_RSI, &rsi));
    for (round = 0; round < 3; round++) {
        const uint64_t rbx = Turns;

        for (left = Turns; left; left--) {
            uint8_t *at;
            uint64_t old;
            bool carry;

            rsi = rsi * r8 + r9;
            at = (uint8_t *)want + (rsi >> 47 & 0xfff8);
            memcpy(&old, at, 8);
            old = LEINT64(old);
            rdx = rsi >> 33 & 1;
            rax = old + rdx;
            carry = rax < old;
            if (rax == old) {
                const uint64_t bytes = LEINT64(rcx);
                memcpy(at, &bytes, 8);
            } else {
                rax = old;
            }
            rcx += rax + 3;
            memcpy(&old, at + 4, 8);
            old = LEINT64(old);
            if (old == (rdx << 32 | (uint32_t)rax)) {
                const uint64_t new = LEINT64(rcx << 32 | left);

                memcpy(at + 4, &new, 8);
            } else {
                rax = (uint32_t)old;
                rdx = old >> 32;
            }
            r11 += rdx + carry;
        }
        OK(uc_reg_write(e.uc, UC_X86_REG_RBX, &rbx));
        OK(uc_emu_start(e.uc, Code, 0, 0, 0));
        OK(uc_reg_read(e.uc, UC_X86_REG_RCX, &got));
        TEST_CHECK(got == rcx);
        OK(uc_reg_read(e.uc, UC_X86_REG_R11, &got));
        TEST_CHECK(got == r11);
        OK(uc_reg_read(e.uc, UC_X86_REG_RSI, &got));
        TEST_CHECK(got == rsi);
    }
    OK(uc_mem_read(e.uc, At, all, sizeof(all)));
    TEST_CHECK(memcmp(all, want, sizeof(all)) == 0);
    OK(uc_close(e.uc));
}

/* One register points to four things in turn. Two of them stay where they are,
 * the others lie on another page each time, or every so many turns. */
static void test_x86_register_of_several_things(void)
{
    enum {
        Turns = 10000,
        Table = 0x200000, /* two of them */
        Near = 0x240000,  /* the things that stay */
        Far = 0x250000,
        FarPages = 64,
        End = 0x300000,
    };
    static const char loop[] =
        "\x48\x8b\x1c\xce" /* mov rbx, qword ptr [rsi + 8*rcx] */
        "\x4c\x03\x03"     /* add r8, qword ptr [rbx] */
        "\x4c\x33\x43\x08" /* xor r8, qword ptr [rbx + 0x8] */
        "\x4c\x89\x43\x10" /* mov qword ptr [rbx + 0x10], r8 */
        "\x48\x89\xd3"     /* mov rbx, rdx */
        "\x48\xff\x03"     /* inc qword ptr [rbx] */
        "\x4c\x03\x43\x08" /* add r8, qword ptr [rbx + 0x8] */
        "\x48\x8b\x1c\xcf" /* mov rbx, qword ptr [rdi + 8*rcx] */
        "\x4c\x03\x43\x18" /* add r8, qword ptr [rbx + 0x18] */
        "\x4c\x01\x43\x20" /* add qword ptr [rbx + 0x20], r8 */
        "\x4c\x89\xcb"     /* mov rbx, r9 */
        "\x4c\x03\x43\x28" /* add r8, qword ptr [rbx + 0x28] */
        "\x48\xff\xc9"     /* dec rcx */
        "\x75\xcf" /* jnz loop */;
    static uint64_t table[2][Turns + 1], all[(End - Near) / 8],
        want[LENGTH(all)];
    const uint64_t exits[1] = {Code + sizeof(loop) - 1};
    const uint64_t rsi = Table, rdi = Table + sizeof(table[0]);
    const uint64_t rdx = Near + 0x800, r9 = Near + 0x5c00;
    uint64_t *const x = want + (rdx - Near) / 8, *const y =
                                                     want + (r9 - Near) / 8;
    int round, i;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    for (i = 0; i < LENGTH(all); i++) {
        want[i] = i * 0x9e3779b97f4a7c15;
        all[i] = LEINT64(want[i]);
    }
    for (i = 1; i <= Turns; i++) {
        table[0][i] = LEINT64(Far + i * 7 % FarPages * 0x1000 + i % 50 * 8);
        table[1][i] =
            LEINT64(Far + i / 40 % FarPages * 0x1000 + 0x400 + i % 30 * 8);
    }
    OK(uc_mem_map(e.uc, Table, End - Table, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(e.uc, Table, table, sizeof(table)));
    OK(uc_mem_write(e.uc, Near, all, sizeof(all)));
    OK(uc_mem_write(e.uc, Code, loop, sizeof(loop) - 1));
    OK(uc_ctl_set_exits(e.uc, exits, 1));
    for (round = 0; round < 12; round++) {
        const uint64_t rcx = Turns;
        uint64_t r8 = round, sum = round;

        for (i = Turns; i > 0; i--) {
            uint64_t *o = want + (LEINT64(table[0][i]) - Near) / 8;

            sum = (sum + o[0]) ^ o[1];
            o[2] = sum;
            x[0]++;
            sum += x[1];
            o = want + (LEINT64(table[1][i]) - Near) / 8;
            sum += o[3];
            o[4] += sum;
            sum += y[5];
        }
        OK(uc_reg_write(e.uc, UC_X86_REG_RSI, &rsi));
        OK(uc_reg_write(e.uc, UC_X86_REG_RDI, &rdi));
        OK(uc_reg_write(e.uc, UC_X86_REG_RDX, &rdx));
        OK(uc_reg_write(e.uc, UC_X86_REG_R9, &r9));
        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &rcx));
        OK(uc_reg_write(e.uc, UC_X86_REG_R8, &r8));
        OK(uc_emu_start(e.uc, Code, 0, 0, 0));
        OK(uc_reg_read(e.uc, UC_X86_REG_R8, &r8));
        TEST_CHECK(r8 == sum);
        TEST_MSG("round %d", round);
    }
    OK(uc_mem_read(e.uc, Near, all, sizeof(all)));
    for (i = 0; i < LENGTH(all); i++) {
        all[i] = LEINT64(all[i]);
    }
    TEST_CHECK(memcmp(all, want, sizeof(all)) == 0);
    OK(uc_close(e.uc));
}

/* All registers have something that is needed behind the accesses, whatever
 * these do on their way: one of them points to two things in turn. */
static void test_x86_all_registers_in_use(void)
{
    enum { Turns = 0xa00, Table = 0x200000 }; /* a second one behind it */
    enum { Things = 2, Data = 0x240000, Distance = 0x10000 };
    enum { Rax, Rdx, Rbp, Rdi, R8, R9, R10, R11, R12, R13, R14, R15, Regs };
    static const char loop[] =
        "\x48\x8b\x1c\xce" /* mov rbx, qword ptr [rsi + 8*rcx] */
        "\x4c\x01\xc0"     /* add rax, r8 */
        "\x4c\x01\xca"     /* add rdx, r9 */
        "\x4c\x01\xd5"     /* add rbp, r10 */
        "\x4c\x01\xdf"     /* add rdi, r11 */
        "\x49\x31\xc4"     /* xor r12, rax */
        "\x49\x31\xd5"     /* xor r13, rdx */
        "\x49\x31\xee"     /* xor r14, rbp */
        "\x49\x31\xff"     /* xor r15, rdi */
        "\x4c\x03\x03"     /* add r8, qword ptr [rbx] */
        "\x4c\x01\x63\x08" /* add qword ptr [rbx + 0x8], r12 */
        "\x48\x8b\x9c\xce\x00\xa0\x00\x00"
        /* mov rbx, qword ptr [rsi + 8*rcx + 0xa000] */
        "\x4c\x03\x0b"     /* add r9, qword ptr [rbx] */
        "\x4c\x89\x7b\x10" /* mov qword ptr [rbx + 0x10], r15 */
        "\x4d\x01\xe1"     /* add r9, r12 */
        "\x4d\x01\xea"     /* add r10, r13 */
        "\x4d\x01\xf3"     /* add r11, r14 */
        "\x4d\x01\xf8"     /* add r8, r15 */
        "\x48\x01\xd0"     /* add rax, rdx */
        "\x48\x01\xfd"     /* add rbp, rdi */
        "\x4c\x01\xea"     /* add rdx, r13 */
        "\x4c\x01\xf7"     /* add rdi, r14 */
        "\x48\xff\xc9"     /* dec rcx */
        "\x75\xb1" /* jnz loop */;
    static const int regs[Regs] = {
        UC_X86_REG_RAX, UC_X86_REG_RDX, UC_X86_REG_RBP, UC_X86_REG_RDI,
        UC_X86_REG_R8,  UC_X86_REG_R9,  UC_X86_REG_R10, UC_X86_REG_R11,
        UC_X86_REG_R12, UC_X86_REG_R13, UC_X86_REG_R14, UC_X86_REG_R15};
    static uint64_t table[Things][0xa000 / 8], want[Things][0x1000 / 8],
        got[0x1000 / 8];
    const uint64_t exits[1] = {Code + sizeof(loop) - 1}, rsi = Table;
    uint64_t r[Regs], value;
    int round, i;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    for (i = 0; i < Things * LENGTH(got); i++) {
        want[i / LENGTH(got)][i % LENGTH(got)] = i * 0x9e3779b97f4a7c15;
    }
    for (i = 0; i <= Turns; i++) {
        table[0][i] = LEINT64(Data + i * 7 % 300 * 8);
        table[1][i] = LEINT64(Data + Distance + i % 500 * 8);
    }
    for (i = 0; i < Regs; i++) {
        r[i] = i * 0x0123456789abcdef;
        OK(uc_reg_write(e.uc, regs[i], &r[i]));
    }
    OK(uc_mem_map(e.uc, Table, sizeof(table), UC_PROT_READ));
    OK(uc_mem_write(e.uc, Table, table, sizeof(table)));
    for (i = 0; i < Things; i++) {
        OK(uc_mem_map(e.uc, Data + i * Distance, 0x1000,
                      UC_PROT_READ | UC_PROT_WRITE));
        for (int j = 0; j < LENGTH(got); j++) {
            got[j] = LEINT64(want[i][j]);
        }
        OK(uc_mem_write(e.uc, Data + i * Distance, got, sizeof(got)));
    }
    OK(uc_mem_write(e.uc, Code, loop, sizeof(loop) - 1));
    OK(uc_ctl_set_exits(e.uc, exits, 1));
    OK(uc_reg_write(e.uc, UC_X86_REG_RSI, &rsi));
    for (round = 0; round < 60; round++) {
        const uint64_t rcx = Turns;

        for (i = Turns; i > 0; i--) {
            uint64_t *const o = want[0] + i * 7 % 300;
            uint64_t *const other = want[1] + i % 500;

            r[Rax] += r[R8];
            r[Rdx] += r[R9];
            r[Rbp] += r[R10];
            r[Rdi] += r[R11];
            r[R12] ^= r[Rax];
            r[R13] ^= r[Rdx];
            r[R14] ^= r[Rbp];
            r[R15] ^= r[Rdi];
            r[R8] += o[0];
            o[1] += r[R12];
            r[R9] += other[0];
            other[2] = r[R15];
            r[R9] += r[R12];
            r[R10] += r[R13];
            r[R11] += r[R14];
            r[R8] += r[R15];
            r[Rax] += r[Rdx];
            r[Rbp] += r[Rdi];
            r[Rdx] += r[R13];
            r[Rdi] += r[R14];
        }
        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &rcx));
        OK(uc_emu_start(e.uc, Code, 0, 0, 0));
        for (i = 0; i < Regs; i++) {
            OK(uc_reg_read(e.uc, regs[i], &value));
            if (!TEST_CHECK(value == r[i])) {
                TEST_MSG("round %d, register %d", round, i);
                break;
            }
        }
        if (i < Regs) {
            break;
        }
    }
    for (i = 0; i < Things; i++) {
        OK(uc_mem_read(e.uc, Data + i * Distance, got, sizeof(got)));
        for (int j = 0; j < LENGTH(got); j++) {
            got[j] = LEINT64(got[j]);
        }
        TEST_CHECK(memcmp(got, want[i], sizeof(got)) == 0);
    }
    OK(uc_close(e.uc));
}

/* Accesses that no place ever serves: to a device, to memory that a hook
 * watches, to the page of the code itself, and over the end of a page. The
 * code changes when that has gone on for long, and nothing else does. */
enum {
    Cells = 0x300000, /* three pages */
    CellDevice = 0x400000,
    ManyTurns = 7000,
};

struct cells {
    uint32_t value[2];
    unsigned loads, stores;
};

static uint64_t on_device_load(uc_engine *uc, uint64_t offset, unsigned size,
                               void *user_data)
{
    struct cells *c = user_data;

    c->loads++;
    return c->value[offset / 4 % 2];
}

static void on_device_store(uc_engine *uc, uint64_t offset, unsigned size,
                            uint64_t value, void *user_data)
{
    struct cells *c = user_data;

    c->stores++;
    c->value[offset / 4 % 2] = value;
}

static void on_cell(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                    int64_t value, void *user_data)
{
    struct cells *c = user_data;

    (*(type == UC_MEM_WRITE ? &c->stores : &c->loads))++;
}

static void test_x86_accesses_without_a_place(void)
{
    static const char *const kinds[] = {"a device", "watched memory",
                                        "the page of the code",
                                        "the ends of pages"};
    /* 0: mov eax, [rsi]; add edx, eax; add [rsi], ecx; mov [rdi], edx;
     * dec ecx; jnz 0b; mov eax, edx */
    static const char code[] = "\x8b\x06\x01\xc2\x01\x0e\x89\x17\xff\xc9"
                               "\x75\xf4\x89\xd0";
    const uint32_t first = 5;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    for (int kind = 0; kind < 4; kind++) {
        uint32_t sum = 0, value = first, eax, now[2];
        uint64_t rdx = 0, rcx = ManyTurns, rsi, rdi, at;
        struct cells c = {{first, 0}, 0, 0};
        uc_hook hook;
        Engine e;

        x86_open(&e);
        at = x86_code(&e, code, sizeof(code) - 1);
        OK(uc_mem_map(e.uc, Cells, 0x3000, UC_PROT_ALL));
        rsi = kind == 0   ? CellDevice
              : kind == 1 ? Cells
              : kind == 2 ? at + 0x80
                          : Cells + 0xffe;
        rdi = kind == 3 ? Cells + 0x1ffe : rsi + 4;
        if (kind == 0) {
            OK(uc_mmio_map(e.uc, CellDevice, 0x1000, on_device_load, &c,
                           on_device_store, &c));
        } else {
            const uint32_t bytes = LEINT32(first);
            OK(uc_mem_write(e.uc, rsi, &bytes, 4));
        }
        if (kind == 1) {
            OK(uc_hook_add(e.uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                           on_cell, &c, Cells, Cells + 7));
        }
        for (uint32_t k = ManyTurns; k; k--) {
            sum += value;
            value += k;
        }
        OK(uc_reg_write(e.uc, UC_X86_REG_RDX, &rdx));
        OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &rcx));
        OK(uc_reg_write(e.uc, UC_X86_REG_RSI, &rsi));
        eax = x86_run(&e, at, UC_X86_REG_RDI, rdi);
        if (kind == 0) {
            memcpy(now, c.value, sizeof(now));
        } else {
            OK(uc_mem_read(e.uc, rsi, &now[0], 4));
            OK(uc_mem_read(e.uc, rdi, &now[1], 4));
            now[0] = LEINT32(now[0]);
            now[1] = LEINT32(now[1]);
        }
        TEST_CHECK(eax == sum && now[0] == value && now[1] == sum);
        TEST_MSG("%s: %x, not %x; in memory %x and %x, not %x and %x",
                 kinds[kind], eax, sum, now[0], now[1], value, sum);
        if (kind < 2) {
            TEST_CHECK(c.loads == 2 * ManyTurns && c.stores == 2 * ManyTurns);
            TEST_MSG("%s: %u loads and %u stores told", kinds[kind], c.loads,
                     c.stores);
        }
        OK(uc_close(e.uc));
    }
}

/* Hundreds of accesses, each of which goes to another page every time, and no
 * two pages are neighbours in the host's memory. The engine notes for each of
 * them that it asks no place any more. */
static void test_x86_many_accesses_that_change(void)
{
    enum { Blocks = 40, Each = 18, Turns = 600 };
    enum { Program = 0x400000, Words = 0x800000, WordPages = 64 };
    /* imul rbx, rbx, 0x5851f42d; inc rbx; mov rsi, rbx; shr rsi, 40;
     * and esi, WordPages * 0x1000 - 4; add eax, [rdi + rsi] */
    static const char access[] = "\x48\x69\xdb\x2d\xf4\x51\x58\x48\xff\xc3"
                                 "\x48\x89\xde\x48\xc1\xee\x28"
                                 "\x81\xe6\xfc\xff\x03\x00\x03\x04\x37";
    static uint8_t code[Blocks * (Each * (sizeof(access) - 1) + 2) + 14];
    static uint32_t memory_of_words[(WordPages + 1) * 0x400];
    uint32_t *const words =
        memory_of_words + 0x400 - (uintptr_t)memory_of_words % 0x1000 / 4;
    const uint32_t end = Code + Size - 1;
    uint64_t rbx = 1, rcx = Turns, rax = 0;
    uint32_t sum = 0, distance;
    size_t n = 0;
    Engine e;
    int i, k;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    for (i = 0; i < Blocks; i++) {
        for (k = 0; k < Each; k++) {
            memcpy(code + n, access, sizeof(access) - 1);
            n += sizeof(access) - 1;
        }
        memcpy(code + n, "\xeb\x00", 2); /* jmp to the next one */
        n += 2;
    }
    memcpy(code + n, "\x48\xff\xc9\x0f\x85", 5); /* dec rcx; jnz Program */
    distance = LEINT32(0 - (uint32_t)(n + 9));
    memcpy(code + n + 5, &distance, 4);
    code[n + 9] = 0xe9; /* jmp to the end of the run */
    distance = LEINT32(end - (Program + (uint32_t)n + 14));
    memcpy(code + n + 10, &distance, 4);
    OK(uc_mem_map(e.uc, Program, 0x8000, UC_PROT_READ | UC_PROT_EXEC));
    OK(uc_mem_write(e.uc, Program, code, sizeof(code)));
    for (i = 0; i < WordPages * 0x400; i++) {
        words[i] = LEINT32((uint32_t)i * 2654435761U);
    }
    for (i = 0; i < WordPages; i++) {
        OK(uc_mem_map_ptr(e.uc, Words + i * 0x1000, 0x1000, UC_PROT_READ,
                          words + (WordPages - 1 - i) * 0x400));
    }

    for (i = 0; i < Turns * Blocks * Each; i++) {
        rbx = rbx * 0x5851f42d + 1;
        /* the pages in the opposite order, and the words in them not */
        k = (int)(rbx >> 40 & (WordPages * 0x1000 - 4)) / 4;
        sum += LEINT32(words[k ^ (WordPages - 1) * 0x400]);
    }
    rbx = 1;
    OK(uc_reg_write(e.uc, UC_X86_REG_RAX, &rax));
    OK(uc_reg_write(e.uc, UC_X86_REG_RBX, &rbx));
    OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &rcx));
    rax = x86_run(&e, Program, UC_X86_REG_RDI, Words);
    TEST_CHECK(rax == sum);
    TEST_MSG("%x, not %x", (unsigned)rax, sum);
    OK(uc_reg_read(e.uc, UC_X86_REG_RCX, &rcx));
    TEST_CHECK(rcx == 0);
    OK(uc_close(e.uc));
}

/* A register that points to two pages in turn makes a place miss, and the
 * engine drops the block for that while it runs. What the block then writes
 * over its own next instruction is seen all the same. */
static void test_x86_block_dropped_by_its_place(void)
{
    /* 0: mov rax, [rdi]; xor rdi, r9; mov [rip + 1f + 1], cl; 1: mov bl, 0;
     * movzx ebx, bl; add r8, rbx; dec ecx; jnz 0b; mov rax, r8 */
    static const char code[] =
        "\x48\x8b\x07\x4c\x31\xcf\x88\x0d\x01\x00\x00\x00\xb3\x00\x0f\xb6"
        "\xdb\x49\x01\xd8\xff\xc9\x75\xe8\x4c\x89\xc0";
    const uint64_t r9 = Cells ^ (Cells + 0x2000), r8 = 0;
    uint64_t rcx = 3 * ManyTurns, sum = 0, at, rax;
    Engine e;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    x86_open(&e);
    at = x86_code(&e, code, sizeof(code) - 1);
    OK(uc_mem_map(e.uc, Cells, 0x3000, UC_PROT_ALL));
    for (uint64_t k = rcx; k; k--) {
        sum += k & 0xff;
    }
    OK(uc_reg_write(e.uc, UC_X86_REG_RCX, &rcx));
    OK(uc_reg_write(e.uc, UC_X86_REG_R8, &r8));
    OK(uc_reg_write(e.uc, UC_X86_REG_R9, &r9));
    rax = x86_run(&e, at, UC_X86_REG_RDI, Cells);
    TEST_CHECK(rax == sum);
    TEST_MSG("%" PRIu64 ", not %" PRIu64, rax, sum);
    OK(uc_close(e.uc));
}

/* The first code that is translated asks for its second page, and the callback
 * starts a run: the first accesses that have places are those of that run, for
 * the supervisor. The code around it is translated behind them, and does not
 * get the same places for the user. */
enum { Table32 = 0x300000, Supervisor = 0x100000, NewPage = 0x6000 };

static bool on_missing_code(uc_engine *uc, uc_mem_type type, uint64_t address,
                            int size, int64_t value, void *user_data)
{
    OK(uc_mem_map(uc, NewPage, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, NewPage, "\x00\x2e", 2));
    OK(uc_emu_start(uc, 0x1000, 0x1004, 0, 0));
    return true;
}

static void write_cp15(uc_engine *uc, uint32_t crn, uint32_t crm,
                       uint64_t value)
{
    uc_arm_cp_reg reg = {.cp = 15, .crn = crn, .crm = crm, .val = value};

    OK(uc_reg_write(uc, UC_ARM_REG_CP_REG, &reg));
}

static void test_arm_places_of_a_run_in_a_fetch(void)
{
    /* Sections of 1 MB for all code, but for one that only the supervisor may
     * read */
    const uint32_t table[0x1000] = {LEINT32(0xc02), LEINT32(Supervisor | 0x402),
                                    LEINT32(0x200c02), LEINT32(0x300c02)};
    const uint32_t load = LEINT32(0xe5910000); /* ldr r0, [r1] */
    const uint32_t address = Supervisor, cpsr = 0x1d3;
    uc_arm_cp_reg sctlr = {.cp = 15, .crn = 1};
    uc_engine *uc;
    uc_hook hook;

    if (!uc_arch_supported(UC_ARCH_ARM)) {
        return;
    }
    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A15));
    OK(uc_mem_map(uc, 0, NewPage, UC_PROT_ALL));
    OK(uc_mem_map(uc, Supervisor, 0x400000 - Supervisor, UC_PROT_ALL));
    OK(uc_mem_write(uc, Table32, table, sizeof(table)));
    OK(uc_mem_write(uc, 0x1000, &load, sizeof(load)));
    OK(uc_mem_write(uc, NewPage - 2, "\x51\xf8", 2)); /* ldrt r2, [r1] */
    write_cp15(uc, 2, 0, Table32);
    write_cp15(uc, 3, 0, 1);
    OK(uc_reg_read(uc, UC_ARM_REG_CP_REG, &sctlr));
    write_cp15(uc, 1, 0, sctlr.val | 1);
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_UNMAPPED, on_missing_code, NULL,
                   1, 0));
    for (int i = 0; i < 4; i++) {
        OK(uc_reg_write(uc, UC_ARM_REG_R1, &address));
        uc_assert_err(UC_ERR_EXCEPTION,
                      uc_emu_start(uc, (NewPage - 2) | 1, NewPage + 2, 0, 0));
        /* The abort has changed the mode. */
        OK(uc_reg_write(uc, UC_ARM_REG_CPSR, &cpsr));
        OK(uc_reg_write(uc, UC_ARM_REG_R1, &address));
        OK(uc_emu_start(uc, 0x1000, 0x1004, 0, 0));
    }
    OK(uc_close(uc));
}

TEST_LIST = {
    {"test_ends_of_pages", test_ends_of_pages},
    {"test_pages_that_wander", test_pages_that_wander},
    {"test_pages_that_change", test_pages_that_change},
    {"test_neighbours_that_change", test_neighbours_that_change},
    {"test_walks", test_walks},
    {"test_neighbours_in_a_snapshot", test_neighbours_in_a_snapshot},
    {"test_x86_code_on_a_page_of_stores", test_x86_code_on_a_page_of_stores},
    {"test_x86_first_store_to_code", test_x86_first_store_to_code},
    {"test_x86_page_tables", test_x86_page_tables},
    {"test_x86_neighbours_that_come", test_x86_neighbours_that_come},
    {"test_x86_pages_that_come_back", test_x86_pages_that_come_back},
    {"test_x86_last_and_first_page", test_x86_last_and_first_page},
    {"test_x86_rows_that_change", test_x86_rows_that_change},
    {"test_x86_many_registers", test_x86_many_registers},
    {"test_x86_wide_among_narrow", test_x86_wide_among_narrow},
    {"test_x86_compare_and_exchange", test_x86_compare_and_exchange},
    {"test_x86_accesses_without_a_place", test_x86_accesses_without_a_place},
    {"test_x86_many_accesses_that_change", test_x86_many_accesses_that_change},
    {"test_x86_block_dropped_by_its_place",
     test_x86_block_dropped_by_its_place},
    {"test_arm_places_of_a_run_in_a_fetch",
     test_arm_places_of_a_run_in_a_fetch},
    {"test_x86_register_of_several_things",
     test_x86_register_of_several_things},
    {"test_x86_all_registers_in_use", test_x86_all_registers_in_use},
    {NULL, NULL},
};
