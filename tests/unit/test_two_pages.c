/* Modified by NeverD contributors, 2026-12-30:
 * use the width of the incremented register. */
/* Original tests of loads and stores that two pages share, NeverD
 * contributors, 2026-12-27. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "access_targets.h"

enum {
    First = 0x20000,
    Second = 0x24000,
    Around = 32, /* bytes on each side that are compared */
    Rounds = 80, /* x86 translates a piece of code that runs over and over */
};

/* The addresses that A crosses the end of the first page from: BEFORE bytes
 * of it are in that page. */
#define FOREACH_PLACE(a, before)                                               \
    for (unsigned before = (a)->step; before < (a)->size; before += (a)->step)

/* Two regions that lie next to each other for the program, and not for the
 * host. */
struct pages {
    uint8_t *first, *second;
};

static void *new_page(void)
{
    uint8_t *page = calloc(1, 2 * Size);

    TEST_ASSERT(page != NULL);
    return page;
}

static uint8_t *aligned(uint8_t *page)
{
    return page + (Size - ((uintptr_t)page & (Size - 1)));
}

struct told {
    unsigned count;
    uint64_t address;
    int size;
};

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *user_data)
{
    struct told *told = user_data;

    if (!told->count++) {
        told->address = address;
        told->size = 0;
    }
    told->size += size;
}

enum observed { Nothing, Second_page, Both_pages };

static void check_values(const struct access *a, enum observed observed)
{
    uint8_t *storage[2] = {new_page(), new_page()};
    const struct pages pages = {aligned(storage[0]), aligned(storage[1])};
    uint8_t *const before_end = pages.first + Size - Around;
    uint8_t expected[2 * Around], bytes[16], zero[16] = {0};
    uc_engine *uc = open_engine(a);
    uc_hook hook;
    struct told told;
    unsigned wrong = 0;

    OK(uc_mem_map_ptr(uc, First, Size, UC_PROT_READ | UC_PROT_WRITE,
                      pages.first));
    OK(uc_mem_map_ptr(uc, Second, Size, UC_PROT_READ | UC_PROT_WRITE,
                      pages.second));
    if (observed != Nothing) {
        OK(uc_hook_add(
            uc, &hook, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, on_access, &told,
            observed == Both_pages ? First : Second, Second + Size - 1));
    }
    for (int round = 0; round < Rounds; round++) {
        FOREACH_PLACE(a, before)
        {
            const uint64_t address = Second - before;
            const unsigned calls = observed == Both_pages ? 1 : 0;

            fill(expected, sizeof(expected));
            memcpy(before_end, expected, Around);
            memcpy(pages.second, expected + Around, Around);

            told.count = 0;
            put_value(uc, a, zero);
            OK(run(uc, a, false, address));
            get_value(uc, a, bytes);
            wrong += !!memcmp(bytes, expected + Around - before, a->size);
            if (!TEST_CHECK(!wrong)) {
                TEST_MSG("%s, %u bytes in the first page, round %d: loaded %s",
                         a->name, before, round, "another value");
                break;
            }
            /* An operand of 16 bytes may be told in two parts. */
            if (calls ? !told.count || told.address != address ||
                            (unsigned)told.size != a->size
                      : a->size < 16 && told.count && observed != Nothing) {
                TEST_CHECK(false);
                TEST_MSG("%s, %u bytes in the first page: %u loads told, "
                         "%d bytes at %#llx",
                         a->name, before, told.count, told.size,
                         (unsigned long long)told.address);
                break;
            }

            fill(expected + Around - before, a->size);
            told.count = 0;
            put_value(uc, a, expected + Around - before);
            OK(run(uc, a, true, address));
            wrong += memcmp(before_end, expected, Around) ||
                     memcmp(pages.second, expected + Around, Around);
            if (!TEST_CHECK(!wrong)) {
                TEST_MSG("%s, %u bytes in the first page, round %d: the store",
                         a->name, before, round);
                break;
            }
            if (calls ? !told.count || told.address != address ||
                            (unsigned)told.size != a->size
                      : a->size < 16 && told.count && observed != Nothing) {
                TEST_CHECK(false);
                TEST_MSG("%s, %u bytes in the first page: %u stores told, "
                         "%d bytes at %#llx",
                         a->name, before, told.count, told.size,
                         (unsigned long long)told.address);
                break;
            }
        }
        if (wrong) {
            break;
        }
    }
    OK(uc_close(uc));
    free(storage[0]);
    free(storage[1]);
}

static void test_values(void)
{
    seed = 1;
    FOREACH_ACCESS(a)
    {
        check_values(a, Nothing);
        check_values(a, Second_page);
        check_values(a, Both_pages);
    }
}

/* Runs that went well, and one whose second page refuses it: that one stores
 * nothing, and the next goes well again. */
static void test_refused(void)
{
    seed = 2;
    FOREACH_ACCESS(a)
    {
        for (int absent = 0; absent < 2; absent++) {
            uc_engine *uc = open_engine(a);
            uint8_t expected[2 * Around], found[2 * Around], bytes[16];
            const uc_err refused =
                absent ? UC_ERR_WRITE_UNMAPPED : UC_ERR_WRITE_PROT;
            /* To AArch64 its 16 bytes are two accesses, the first of which
             * may have been made. */
            const unsigned made =
                a->arch == UC_ARCH_ARM64 && a->size == 16 ? 8 : 0;
            uc_err err;

            OK(uc_mem_map(uc, First, Size, UC_PROT_READ | UC_PROT_WRITE));
            OK(uc_mem_map(uc, Second, Size, UC_PROT_READ | UC_PROT_WRITE));
            FOREACH_PLACE(a, before)
            {
                const uint64_t address = Second - before;

                fill(expected, sizeof(expected));
                OK(uc_mem_write(uc, Second - Around, expected,
                                sizeof(expected)));
                fill(bytes, sizeof(bytes));
                for (int i = 0; i < Rounds; i++) {
                    put_value(uc, a, expected + Around - before);
                    OK(run(uc, a, true, address));
                    OK(run(uc, a, false, address));
                }
                if (absent) {
                    OK(uc_mem_unmap(uc, Second, Size));
                } else {
                    OK(uc_mem_protect(uc, Second, Size, UC_PROT_READ));
                }
                put_value(uc, a, bytes);
                err = run(uc, a, true, address);
                TEST_CHECK(err == refused);
                TEST_MSG("%s, %u bytes in the first page: the store ends "
                         "with %s",
                         a->name, before, uc_strerror(err));
                OK(uc_mem_read(uc, Second - Around, found, Around));
                if (before >= made) {
                    memcpy(expected + Around - before, found + Around - before,
                           made);
                }
                TEST_CHECK(!memcmp(found, expected, Around));
                TEST_MSG("%s, %u bytes in the first page: a store that the "
                         "second page refuses has changed the first",
                         a->name, before);
                err = run(uc, a, false, address);
                TEST_CHECK(err == (absent ? UC_ERR_READ_UNMAPPED : UC_ERR_OK));
                TEST_MSG("%s, %u bytes in the first page: the load ends with "
                         "%s",
                         a->name, before, uc_strerror(err));
                if (absent) {
                    OK(uc_mem_map(uc, Second, Size,
                                  UC_PROT_READ | UC_PROT_WRITE));
                } else {
                    OK(uc_mem_protect(uc, Second, Size,
                                      UC_PROT_READ | UC_PROT_WRITE));
                }
                put_value(uc, a, bytes);
                OK(run(uc, a, true, address));
                OK(uc_mem_read(uc, address, found, a->size));
                TEST_CHECK(!memcmp(found, bytes, a->size));
                TEST_MSG("%s, %u bytes in the first page: the store behind "
                         "the refused one",
                         a->name, before);
            }
            OK(uc_close(uc));
        }
    }
}

/* What a store of two pages does to memory under a snapshot is undone. */
static void test_snapshots(void)
{
    seed = 3;
    FOREACH_ACCESS(a)
    {
        uc_engine *uc = open_engine(a);
        uc_context *context;
        uint8_t kept[2 * Around], expected[2 * Around], found[2 * Around];

        OK(uc_mem_map(uc, First, Size, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_map(uc, Second, Size, UC_PROT_READ | UC_PROT_WRITE));
        fill(kept, sizeof(kept));
        OK(uc_mem_write(uc, Second - Around, kept, sizeof(kept)));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_context_alloc(uc, &context));
        for (int round = 0; round < 3; round++) {
            OK(uc_context_save(uc, context));
            FOREACH_PLACE(a, before)
            {
                memcpy(expected, kept, sizeof(kept));
                fill(expected + Around - before, a->size);
                /* The load has both pages looked up before the first store
                 * copies them. */
                OK(run(uc, a, false, Second - before));
                put_value(uc, a, expected + Around - before);
                OK(run(uc, a, true, Second - before));
                OK(run(uc, a, true, Second - before));
                OK(uc_mem_read(uc, Second - Around, found, sizeof(found)));
                TEST_CHECK(!memcmp(found, expected, sizeof(found)));
                TEST_MSG("%s, %u bytes in the first page: the store", a->name,
                         before);
                OK(uc_context_restore(uc, context));
                OK(uc_mem_read(uc, Second - Around, found, sizeof(found)));
                TEST_CHECK(!memcmp(found, kept, sizeof(found)));
                TEST_MSG("%s, %u bytes in the first page, round %d: the store "
                         "outlives the snapshot",
                         a->name, before, round);
            }
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

/* Code at the beginning of the second page, which a store from the first one
 * reaches: it adds one, or two, to a register. */
static const struct {
    const char *access;
    int reg;
    unsigned size, written; /* bytes of the instruction */
    const char *one, *two;
} programs[] = {
    {"mov rax, [rdi]", UC_X86_REG_RBX, 4, 4, "\x48\x83\xc3\x01",
     "\x48\x83\xc3\x02"},
    {"mov eax, [edi]", UC_X86_REG_EBX, 3, 3, "\x83\xc3\x01", "\x83\xc3\x02"},
    {"ldr r0, [r1]", UC_ARM_REG_R2, 4, 1, "\x01\x20\x82\xe2",
     "\x02\x20\x82\xe2"},
    {"ldr x0, [x1]", UC_ARM64_REG_X2, 4, 4, "\x42\x04\x00\x91",
     "\x42\x08\x00\x91"},
    {"RV32 lw a0, (a1)", UC_RISCV_REG_A2, 4, 3, "\x13\x06\x16\x00",
     "\x13\x06\x26\x00"},
    {"RV64 ld a0, (a1)", UC_RISCV_REG_A2, 4, 3, "\x13\x06\x16\x00",
     "\x13\x06\x26\x00"},
    {"PPC64 ld 3, 0(4)", UC_PPC_REG_5, 4, 4, "\x38\xa5\x00\x01",
     "\x38\xa5\x00\x02"},
    {"lg %r2, 0(%r3)", UC_S390X_REG_R4, 4, 4, "\xa7\x4b\x00\x01",
     "\xa7\x4b\x00\x02"},
    {"move.l (a0), d0", UC_M68K_REG_D1, 2, 2, "\x52\x81", "\x54\x81"},
    {"ld.w %d2, [%a4]", UC_TRICORE_REG_D3, 2, 2, "\xc2\x13", "\xc2\x23"},
};

/* With EXITS every run is translated, on x86 too, where short ones are not. */
static void check_code(size_t program, const struct access *a, bool exits)
{
    const char *const one = programs[program].one;
    const char *const two = programs[program].two;
    const unsigned size = programs[program].size;
    const unsigned in_second = programs[program].written;
    uint64_t ends[] = {Code + a->load_size, Code + 0x100 + a->store_size,
                       Second + size};
    uc_engine *uc = open_engine(a);
    uint64_t value;

    OK(uc_mem_map(uc, First, Size, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(uc, Second, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Second, one, size));
    if (exits) {
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, ends, LENGTH(ends)));
    }
    for (int round = 0; round < 2 * Rounds; round++) {
        const int adds = 1 + (round / 20 & 1);
        uint8_t bytes[16] = {0};

        memcpy(bytes + a->size - in_second, adds == 1 ? one : two, in_second);
        put_value(uc, a, bytes);
        OK(run(uc, a, true, Second + in_second - a->size));
        write_word(uc, programs[program].reg, 0, wide_words(a->arch, a->mode));
        OK(uc_emu_start(uc, Second, Second + size, 0, 0));
        value = read_word(uc, programs[program].reg);
        if (!TEST_CHECK(value == (uint64_t)adds)) {
            TEST_MSG("%s, %s, round %d: the code that it stored adds %llu, "
                     "not %d",
                     a->name, exits ? "exits" : "an end", round,
                     (unsigned long long)value, adds);
            break;
        }
    }
    OK(uc_close(uc));
}

static void test_code(void)
{
    for (size_t p = 0; p < LENGTH(programs); p++) {
        const struct access *a = accesses;

        while (strcmp(a->name, programs[p].access)) {
            a++;
        }
        if (uc_arch_supported(a->arch)) {
            check_code(p, a, false);
            check_code(p, a, true);
        }
    }
}

TEST_LIST = {
    {"test_two_pages_values", test_values},
    {"test_two_pages_refused", test_refused},
    {"test_two_pages_snapshots", test_snapshots},
    {"test_two_pages_code", test_code},
    {NULL, NULL},
};
