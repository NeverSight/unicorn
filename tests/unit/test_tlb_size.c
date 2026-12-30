/* Modified by NeverD contributors, 2026-12-30: use guest register widths. */
/* Original tests of programs that use more pages than the TLB has slots for at
 * first, and of pages that share a slot, NeverD contributors, 2026-12-27.
 * Modified by NeverD contributors, 2026-12-29: grouped TLB slots and resizing.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "access_targets.h"

enum {
    Near = 0x100000,   /* pages in a row */
    Far = 0x10100000,  /* these have the slots of the first of them, however
                          large the TLB is */
    Near_pages = 1000, /* of Size bytes each */
    Far_pages = 60,
    Pages = Near_pages + Far_pages,
    Passes = 24, /* over the near ones, behind which all of them are in the
                    TLB, however it grows */
};

static uint64_t page_address(unsigned page)
{
    return page < Near_pages ? Near + (uint64_t)page * Size
                             : Far + (uint64_t)(page - Near_pages) * Size;
}

static unsigned random_below(unsigned limit)
{
    const unsigned high = random_byte();
    const unsigned middle = random_byte();

    return (high << 16 | middle << 8 | random_byte()) % limit;
}

static uc_engine *open_with_pages(const struct access *a, bool own_tlb)
{
    uc_engine *uc = open_engine(a);

    if (a->arch == UC_ARCH_S390X) {
        const uint64_t mask = 3ull << 31; /* addresses of 64 bits */

        OK(uc_reg_write(uc, UC_S390X_REG_PSWM, &mask));
    }
    if (own_tlb) {
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    }
    OK(uc_mem_map(uc, Near, (size_t)Near_pages * Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, Far, (size_t)Far_pages * Size, UC_PROT_ALL));
    return uc;
}

static bool on_fill(uc_engine *uc, uint64_t address, uc_mem_type type,
                    uc_tlb_entry *result, void *user_data)
{
    result->paddr = address;
    result->perms = UC_PROT_ALL;
    ++*(unsigned *)user_data;
    return true;
}

/* A program that goes through its pages again and again: each is translated
 * once at first, however often the TLB grows, and not at all in the end. */
static void test_pages_stay(void)
{
    FOREACH_ACCESS(a)
    {
        uc_engine *uc = open_with_pages(a, true);
        unsigned fills = 0, wrong = 0;
        uc_hook hook;

        OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, &fills, Near,
                       Near + (uint64_t)Near_pages * Size - 1));
        for (unsigned page = 0; page < Near_pages; page++) {
            uint8_t bytes[16] = {0};

            memcpy(bytes, &page, sizeof(page));
            OK(uc_mem_write(uc, page_address(page), bytes, sizeof(bytes)));
        }
        for (int pass = 0; pass < Passes; pass++) {
            fills = 0;
            for (unsigned page = 0; page < Near_pages; page++) {
                uint8_t expected[16] = {0}, bytes[16];

                memcpy(expected, &page, sizeof(page));
                OK(run(uc, a, false, page_address(page)));
                get_value(uc, a, bytes);
                wrong += !!memcmp(bytes, expected, a->size);
            }
            if (pass == 0) {
                TEST_CHECK(fills == Near_pages);
                TEST_MSG("%s: %u pages translated in the first pass, not %u",
                         a->name, fills, (unsigned)Near_pages);
            }
        }
        TEST_CHECK(fills == 0);
        TEST_MSG("%s: %u of %u pages translated in the last pass", a->name,
                 fills, (unsigned)Near_pages);
        TEST_CHECK(!wrong);
        TEST_MSG("%s: %u loads of another value", a->name, wrong);
        OK(uc_close(uc));
    }
}

enum {
    Slots = 3,
    First = Near + 5 * Size, /* and not the first page of a table */
};

/* Loads and stores in nine pages, of which three at a time, DISTANCE bytes from
 * one to the next, share a slot: those that have lost it are kept beside the
 * table, and each page is translated once. */
static void share_slots(uc_engine *uc, const struct access *a,
                        uint64_t distance)
{
    enum { Count = 3 * Slots, Accesses = 900 };

    uint8_t expected[Count][16] = {{0}};
    unsigned fills = 0, wrong = 0;
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, &fills, First,
                   First + 3 * distance));
    seed = 6;
    for (int n = 0; n < Accesses; n++) {
        const unsigned page = random_below(Count);
        const uint64_t address =
            First + page % Slots * Size + page / Slots * distance;
        const bool store = random_byte() & 1;
        uint8_t bytes[16];

        if (store) {
            fill(expected[page], a->size);
            put_value(uc, a, expected[page]);
        }
        OK(run(uc, a, store, address));
        get_value(uc, a, bytes);
        wrong += !!memcmp(bytes, expected[page], a->size);
    }
    TEST_CHECK(fills == Count);
    TEST_MSG("%s: %u pages translated, not %u", a->name, fills,
             (unsigned)Count);
    TEST_CHECK(!wrong);
    TEST_MSG("%s: %u other values", a->name, wrong);
}

/* Pages that share a slot however large the TLB is. */
static void test_pages_of_one_slot(void)
{
    const uint64_t distance = Far - Near;

    FOREACH_ACCESS(a)
    {
        uc_engine *uc = open_with_pages(a, true);

        OK(uc_mem_map(uc, First + 2 * distance, Slots * Size, UC_PROT_ALL));
        share_slots(uc, a, distance);
        OK(uc_close(uc));
    }
}

/* Once the table grows beyond 4,096 entries, one mark can cover several
 * slots. Fill a dense group and both ends of sparse groups. A flush must
 * force a new translation for every page, even for a pair sharing a mark. */
static void test_flush_grouped_slots(void)
{
    enum { Base = 0x2000000, Pages = 8192, Warm = 5000, Dense = 64 };
    static const unsigned sparse[] = {0, 1, 126, 127, 128, 129, 8190, 8191};

    FOREACH_ACCESS(a)
    {
        uc_engine *uc;
        uc_hook hook;
        unsigned fills = 0;
        size_t page_size;

        if (a > accesses && a->arch == a[-1].arch) {
            continue;
        }
        uc = open_with_pages(a, true);
        OK(uc_query(uc, UC_QUERY_PAGE_SIZE, &page_size));
        OK(uc_mem_map(uc, Base, Pages * page_size, UC_PROT_ALL));
        OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, &fills, Base,
                       Base + Pages * page_size - 1));
        for (unsigned i = 0; i < Warm; ++i) {
            OK(run(uc, a, false, Base + i * page_size));
        }
        for (unsigned pass = 0; pass < 3; ++pass) {
            OK(uc_ctl_flush_tlb(uc));
            fills = 0;
            for (unsigned i = 0; i < LENGTH(sparse); ++i) {
                OK(run(uc, a, false, Base + sparse[i] * page_size));
            }
            for (unsigned i = 0; i < Dense; ++i) {
                OK(run(uc, a, false, Base + (256 + i) * page_size));
            }
            TEST_CHECK(fills == LENGTH(sparse) + Dense);
            TEST_MSG("%s, pass %u, %u translations", a->name, pass, fills);
        }
        OK(uc_close(uc));
    }
}

/* Ten pages, 64 pages apart, fit in the expanded table. After enough
 * sparse flushes they compete for one slot and the eight victim entries.
 * Walk them twice to tell these cases apart by their refill counts. */
static unsigned count_refills(uc_engine *uc, const struct access *a,
                              size_t distance, unsigned count)
{
    unsigned fills = 0;
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, &fills, First,
                   First + count * distance));
    for (unsigned i = 0; i < 2 * count; ++i) {
        OK(run(uc, a, false, First + (i % count) * distance));
    }
    OK(uc_hook_del(uc, hook));
    return fills;
}

static void test_small_tlb(void)
{
    enum { Expanded = 640, Stride = 64, Competing = 10, Flushes = 512 };

    FOREACH_ACCESS(a)
    {
        uc_engine *uc;
        size_t page_size;
        unsigned fills;

        if (a > accesses && a->arch == a[-1].arch) {
            continue;
        }
        uc = open_with_pages(a, true);
        OK(uc_query(uc, UC_QUERY_PAGE_SIZE, &page_size));
        for (unsigned i = 0; i < Expanded; ++i) {
            OK(run(uc, a, false, First + i * page_size));
        }
        OK(uc_ctl_flush_tlb(uc));
        fills = count_refills(uc, a, Stride * page_size, Competing);
        TEST_CHECK(fills == Competing);
        TEST_MSG("%s, expanded table, %u translations", a->name, fills);

        /* At most 64 bytes per entry and one bit per slot. After 512
         * flushes the scans have covered the size of the table. */
        OK(uc_ctl_flush_tlb(uc));
        for (unsigned i = 0; i < Flushes; ++i) {
            OK(run(uc, a, false, Near));
            OK(run(uc, a, false, Near + Size));
            OK(uc_ctl_flush_tlb(uc));
        }
        fills = count_refills(uc, a, Stride * page_size, Competing);
        TEST_CHECK(fills == 2 * Competing);
        TEST_MSG("%s, reduced table, %u translations", a->name, fills);
        OK(uc_ctl_flush_tlb(uc));
        share_slots(uc, a, Stride * page_size);
        OK(uc_close(uc));
    }
}

/* The first write to a page behind a snapshot copies it. The program sees the
 * copy, also where the page has lost its slot to another one before. */
static void test_copied_page(void)
{
    FOREACH_ACCESS(a)
    {
        uc_engine *uc = open_with_pages(a, false);
        uint8_t before[16], after[16], bytes[16];
        uc_context *snapshot;

        seed = 8;
        fill(before, a->size);
        fill(after, a->size);
        OK(uc_mem_write(uc, First, before, a->size));
        OK(uc_context_alloc(uc, &snapshot));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_context_save(uc, snapshot));
        OK(run(uc, a, false, First));
        OK(run(uc, a, false, First + (uint64_t)(Far - Near)));
        OK(uc_mem_write(uc, First, after, a->size));
        OK(run(uc, a, false, First));
        get_value(uc, a, bytes);
        TEST_CHECK(!memcmp(bytes, after, a->size));
        TEST_MSG("%s: the page as it was before the write", a->name);
        OK(uc_context_restore(uc, snapshot));
        OK(run(uc, a, false, First));
        get_value(uc, a, bytes);
        TEST_CHECK(!memcmp(bytes, before, a->size));
        TEST_MSG("%s: the page as it was behind the snapshot", a->name);
        OK(uc_context_free(snapshot));
        OK(uc_close(uc));
    }
}

/* An instruction that flushes one page flushes that one, whether it has its
 * slot or has lost it to another page, and leaves the other page alone. */
static void test_flushed_page(void)
{
    static const struct {
        uc_arch arch;
        unsigned size;
        unsigned shift; /* of the address in its register */
        const char *code;
    } flushes[] = {
        {UC_ARCH_X86, 3, 0, "\x0f\x01\x3f"},     /* invlpg [rdi] */
        {UC_ARCH_ARM, 4, 0, "\x37\x1f\x08\xee"}, /* mcr p15, 0, r1, c8, c7, 1 */
        {UC_ARCH_ARM64, 4, 12, "\x21\x87\x08\xd5"}, /* tlbi vae1, x1 */
    };
    const uint64_t other = First + (uint64_t)(Far - Near);

    FOREACH_ACCESS(a)
    {
        unsigned f = 0, fills = 0;
        uint64_t value;
        uc_engine *uc;
        uc_hook hook;

        while (f < LENGTH(flushes) && flushes[f].arch != a->arch) {
            f++;
        }
        if (f == LENGTH(flushes)) {
            continue;
        }
        uc = open_with_pages(a, true);
        value = First >> flushes[f].shift;
        OK(uc_mem_write(uc, Code + 0x200, flushes[f].code, flushes[f].size));
        OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_fill, &fills, First,
                       other + Size - 1));
        OK(run(uc, a, false, First));
        OK(run(uc, a, false, other));
        TEST_CHECK(fills == 2);
        for (unsigned turn = 0; turn < 4; turn++) {
            /* The first one has lost its slot in turn 0 only. */
            fills = 0;
            write_word(uc, a->address, value, wide_words(a->arch, a->mode));
            OK(uc_emu_start(uc, Code + 0x200, Code + 0x200 + flushes[f].size, 0,
                            0));
            OK(run(uc, a, false, other));
            TEST_CHECK(fills == 0);
            TEST_MSG("%s, turn %u: the other page is flushed", a->name, turn);
            OK(run(uc, a, false, First));
            TEST_CHECK(fills == 1);
            TEST_MSG("%s, turn %u: the page is not flushed", a->name, turn);
        }
        OK(uc_close(uc));
    }
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    ++*(unsigned *)user_data;
}

/* Loads and stores all over the pages, each compared with what memory has to
 * hold, while hooks come and go, pages are protected and taken away, and the
 * TLB is flushed. */
static void test_random_accesses(void)
{
    enum { Rounds = 40, Accesses = 200 };

    FOREACH_ACCESS(a)
    {
        uint8_t *memory = calloc(Pages, Size), *found = malloc(Size);
        uc_engine *uc = open_with_pages(a, false);
        unsigned wrong = 0, not_told = 0, told_others = 0;

        TEST_ASSERT(memory != NULL && found != NULL);
        seed = 4;
        for (int round = 0; round < Rounds && !wrong; round++) {
            const unsigned first = random_below(Pages);
            const unsigned last = first + random_below(Pages - first);
            const bool observed = round % 3 == 2;
            unsigned told = 0;
            uc_hook hook;

            if (observed) {
                OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                               on_access, &told, page_address(first),
                               page_address(last) + Size - 1));
            }
            for (int i = 0; i < Accesses; i++) {
                const unsigned page = random_below(Pages);
                const unsigned offset =
                    random_below((Size - a->size) / a->step) * a->step;
                const uint64_t address = page_address(page) + offset;
                uint8_t *const expected = memory + page * Size + offset;
                uint8_t bytes[16];

                told = 0;
                if (random_byte() & 1) {
                    fill(expected, a->size);
                    put_value(uc, a, expected);
                    OK(run(uc, a, true, address));
                    OK(uc_mem_read(uc, address, bytes, a->size));
                } else {
                    OK(run(uc, a, false, address));
                    get_value(uc, a, bytes);
                }
                wrong += !!memcmp(bytes, expected, a->size);
                if (observed) {
                    const bool inside = page >= first && page <= last;

                    not_told += inside && !told;
                    told_others += !inside && told;
                }
            }
            if (observed) {
                OK(uc_hook_del(uc, hook));
            }
            /* One page is read-only or absent for a while. */
            const uint64_t address = page_address(first);
            uint8_t *const expected = memory + first * Size;
            uint8_t bytes[16];

            memcpy(bytes, expected, sizeof(bytes));
            bytes[0] ^= 1;
            put_value(uc, a, bytes);
            if (round & 1) {
                OK(uc_mem_protect(uc, address, Size, UC_PROT_READ));
                uc_assert_err(UC_ERR_WRITE_PROT, run(uc, a, true, address));
                OK(uc_mem_protect(uc, address, Size, UC_PROT_ALL));
            } else {
                OK(uc_mem_unmap(uc, address, Size));
                uc_assert_err(UC_ERR_WRITE_UNMAPPED, run(uc, a, true, address));
                uc_assert_err(UC_ERR_READ_UNMAPPED, run(uc, a, false, address));
                OK(uc_mem_map(uc, address, Size, UC_PROT_ALL));
                memset(expected, 0, Size);
            }
            OK(run(uc, a, false, address));
            get_value(uc, a, bytes);
            wrong += !!memcmp(bytes, expected, a->size);
            if (round % 8 == 7) {
                OK(uc_ctl_flush_tlb(uc));
            }
        }
        for (unsigned page = 0; page < Pages; page++) {
            OK(uc_mem_read(uc, page_address(page), found, Size));
            wrong += !!memcmp(found, memory + page * Size, Size);
        }
        TEST_CHECK(!wrong);
        TEST_MSG("%s: %u other values", a->name, wrong);
        TEST_CHECK(!not_told && !told_others);
        TEST_MSG("%s: %u accesses not told to a hook, %u others told", a->name,
                 not_told, told_others);
        OK(uc_close(uc));
        free(memory);
        free(found);
    }
}

/* What the stores of these write: an instruction that adds one to the register
 * of the value, or two, and nothing that follows it. */
static const struct {
    const char *access, *one, *two;
} codes[] = {
    {"mov eax, [rdi]", "\x83\xc0\x01\x90", "\x83\xc0\x02\x90"},
    {"mov eax, [edi]", "\x83\xc0\x01\x90", "\x83\xc0\x02\x90"},
    {"ldr r0, [r1]", "\x01\x00\x80\xe2", "\x02\x00\x80\xe2"},
    {"ldr w0, [x1]", "\x00\x04\x00\x11", "\x00\x08\x00\x11"},
    {"RV32 lw a0, (a1)", "\x13\x05\x15\x00", "\x13\x05\x25\x00"},
    {"RV64 lwu a0, (a1)", "\x13\x05\x15\x00", "\x13\x05\x25\x00"},
    {"PPC32 lwz 3, 0(4)", "\x38\x63\x00\x01", "\x38\x63\x00\x02"},
    {"PPC64 ld 3, 0(4)", "\x38\x63\x00\x01\x60\x00\x00\x00",
     "\x38\x63\x00\x02\x60\x00\x00\x00"},
    {"llgf %r2, 0(%r3)", "\xa7\x2b\x00\x01", "\xa7\x2b\x00\x02"},
    {"move.l (a0), d0", "\x52\x80\x4e\x71", "\x54\x80\x4e\x71"},
    {"ld.w %d2, [%a4]", "\xc2\x12\x00\x00", "\xc2\x22\x00\x00"},
    {"lw $2, 0($3)", "\x24\x42\x00\x01", "\x24\x42\x00\x02"},
    {"ld $2, 0($3)", "\x01\x00\x42\x24\x00\x00\x00\x00",
     "\x02\x00\x42\x24\x00\x00\x00\x00"},
    {"ld [%o1], %o0", "\x90\x02\x20\x01", "\x90\x02\x20\x02"},
    {"ldx [%o1], %o0", "\x90\x02\x20\x01\x01\x00\x00\x00",
     "\x90\x02\x20\x02\x01\x00\x00\x00"},
};

/* What the instruction at PAGE adds. */
static uint64_t added(uc_engine *uc, const struct access *a, unsigned page)
{
    const uint64_t begin = page_address(page);

    write_word(uc, a->value, 0, wide_words(a->arch, a->mode));
    OK(uc_emu_start(uc, begin, begin + a->size, 0, 0));
    return read_word(uc, a->value);
}

/* x86 translates what runs once if it has a list of exits, and keeps it as long
 * as the list stays the same: the code of each page goes on to one of them. */
static void prepare_x86(uc_engine *uc, const struct access *a)
{
    static const uint8_t go_on[] = {
        0xba, 0x00, (Code + 0x200) >> 8 & 0xff, Code >> 16, 0x00, /* mov edx */
        0xff, 0xe2,                                               /* jmp rdx */
    };
    uint64_t exits[] = {Code + a->load_size, Code + 0x100 + a->store_size,
                        Code + 0x200};

    for (unsigned page = 0; page < Near_pages; page++) {
        OK(uc_mem_write(uc, page_address(page) + a->size, go_on,
                        sizeof(go_on)));
    }
    OK(uc_ctl_exits_enable(uc));
    OK(uc_ctl_set_exits(uc, exits, LENGTH(exits)));
}

/* A program that writes code to its pages, runs it, and changes it. They are in
 * the TLB as plain memory when their code is translated, most of them since the
 * TLB was smaller, and each store that changes the code has to be seen. */
static void test_code_on_many_pages(void)
{
    for (size_t i = 0; i < LENGTH(codes); i++) {
        FOREACH_ACCESS(a)
        {
            uint8_t one[16], two[16];
            unsigned first = 0, second = 0;
            uc_engine *uc;

            if (strcmp(a->name, codes[i].access)) {
                continue;
            }
            memcpy(one, codes[i].one, a->size);
            memcpy(two, codes[i].two, a->size);
            uc = open_with_pages(a, false);
            if (a->arch == UC_ARCH_X86) {
                prepare_x86(uc, a);
            }
            for (unsigned n = 0; n < Passes * Near_pages; n++) {
                put_value(uc, a, one);
                OK(run(uc, a, true, page_address(n % Near_pages)));
            }
            for (unsigned page = 0; page < Near_pages; page++) {
                first += added(uc, a, page) == 1;
            }
            for (unsigned n = 0; n < Near_pages; n++) {
                put_value(uc, a, two);
                OK(run(uc, a, true, page_address(n * 7 % Near_pages)));
            }
            for (unsigned page = 0; page < Near_pages; page++) {
                second += added(uc, a, page) == 2;
            }
            TEST_CHECK(first == Near_pages);
            TEST_MSG("%s: %u of %u pages with the first code", a->name, first,
                     (unsigned)Near_pages);
            TEST_CHECK(second == Near_pages);
            TEST_MSG("%s: %u of %u pages with the changed code", a->name,
                     second, (unsigned)Near_pages);
            OK(uc_close(uc));
        }
    }
}

/* What can happen to the data between two runs of a program. */
enum {
    Written,
    Unmapped,
    Protected,
    Flushed,
    Hooked,
    Moved, /* the program goes on with the page of another address */
    Events
};

/* A program that is called again and again for one instruction, a store or a
 * load, and has its code and its data in pages that share a slot of a small
 * TLB: x86 interprets it, and gives the pages slots of their own in time where
 * that is possible. What happens to the data holds from the next run. */
static void test_short_runs(void)
{
    enum { Runs = 1200 };
    static const uint64_t distances[] = {0x100000, Far - Near};

    FOREACH_ACCESS(a)
    {
        for (int i = 0; i < Events * (int)LENGTH(distances); i++) {
            const int event = i % Events;
            uint64_t data = Code + distances[i / Events];
            uc_engine *uc = open_with_pages(a, false);
            unsigned told = 0, wrong = 0;
            uint8_t expected[16], bytes[16];
            uc_hook hook;

            seed = i;
            OK(uc_mem_map(uc, Code + (Far - Near), Size, UC_PROT_ALL));
            for (int half = 0; half < 2; half++) {
                for (int n = 0; n < Runs; n += 2) {
                    fill(expected, a->size);
                    put_value(uc, a, expected);
                    OK(run(uc, a, true, data));
                    memset(bytes, 0, sizeof(bytes));
                    put_value(uc, a, bytes);
                    OK(run(uc, a, false, data));
                    get_value(uc, a, bytes);
                    wrong += !!memcmp(bytes, expected, a->size);
                }
                switch (half ? -1 : event) {
                case Written:
                    fill(expected, a->size);
                    OK(uc_mem_write(uc, data, expected, a->size));
                    break;
                case Unmapped:
                    OK(uc_mem_unmap(uc, data, Size));
                    uc_assert_err(UC_ERR_READ_UNMAPPED,
                                  run(uc, a, false, data));
                    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                                  run(uc, a, true, data));
                    OK(uc_mem_map(uc, data, Size, UC_PROT_ALL));
                    memset(expected, 0, sizeof(expected));
                    break;
                case Protected:
                    OK(uc_mem_protect(uc, data, Size, UC_PROT_READ));
                    uc_assert_err(UC_ERR_WRITE_PROT, run(uc, a, true, data));
                    break;
                case Flushed:
                    OK(uc_ctl_flush_tlb(uc));
                    break;
                case Hooked:
                    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, on_access,
                                   &told, data, data + Size - 1));
                    OK(run(uc, a, false, data));
                    TEST_CHECK(told > 0);
                    TEST_MSG("%s: a hook was not told", a->name);
                    OK(uc_hook_del(uc, hook));
                    told = 0;
                    break;
                case Moved:
                    data += Size;
                    fill(expected, a->size);
                    OK(uc_mem_map(uc, Code + (Far - Near) + Size, Size,
                                  UC_PROT_ALL));
                    OK(uc_mem_write(uc, data, expected, a->size));
                    break;
                default:
                    break;
                }
                OK(run(uc, a, false, data));
                get_value(uc, a, bytes);
                wrong += !!memcmp(bytes, expected, a->size);
                if (!half && event == Protected) {
                    OK(uc_mem_protect(uc, data, Size, UC_PROT_ALL));
                }
            }
            TEST_CHECK(!wrong && !told);
            TEST_MSG("%s, distance 0x%" PRIx64 ", event %d: %u other values, "
                     "%u accesses told to a hook that is gone",
                     a->name, distances[i / Events], event, wrong, told);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_pages_stay", test_pages_stay},
             {"test_pages_of_one_slot", test_pages_of_one_slot},
             {"test_flush_grouped_slots", test_flush_grouped_slots},
             {"test_small_tlb", test_small_tlb},
             {"test_copied_page", test_copied_page},
             {"test_flushed_page", test_flushed_page},
             {"test_random_accesses", test_random_accesses},
             {"test_code_on_many_pages", test_code_on_many_pages},
             {"test_short_runs", test_short_runs},
             {NULL, NULL}};
