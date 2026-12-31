/* Modified by NeverD contributors, 2026-12-30: register and data widths. */
/* Original tests of the page table entries of RISC-V, NeverD contributors,
 * 2026-12-27. Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"
#include "test_word.h"

enum {
    Code = 0x10000,
    Tables = 0x100000, /* a page for each level, the root first */
    Data = 0x400000,
    PageSize = 0x1000,

    Valid = 1 << 0,
    Read = 1 << 1,
    Write = 1 << 2,
    Execute = 1 << 3,
    Accessed = 1 << 6,
    Dirty = 1 << 7,
};

struct scheme {
    uc_mode mode;
    unsigned number;  /* in satp */
    unsigned levels;
    unsigned entry;   /* bytes */
    unsigned bits;    /* of an address in one level */
    uint64_t highest; /* a physical page */
};

static const struct scheme schemes[] = {
    {UC_MODE_RISCV32, 1, 2, 4, 10, 0x3fffff000},
    {UC_MODE_RISCV64, 8, 3, 8, 9, 0xfffffffffff000},
    {UC_MODE_RISCV64, 9, 4, 8, 9, 0xfffffffffff000},
    {UC_MODE_RISCV64, 10, 5, 8, 9, 0xfffffffffff000},
};

static uint64_t entry_at(const struct scheme *s, unsigned level,
                         uint64_t address)
{
    const unsigned shift = 12 + (s->levels - 1 - level) * s->bits;

    return Tables + level * PageSize +
           (address >> shift & ((1u << s->bits) - 1)) * s->entry;
}

static void write_entry(uc_engine *uc, const struct scheme *s, uint64_t at,
                        uint64_t entry)
{
    const uint64_t in_memory = LEINT64(entry);

    OK(uc_mem_write(uc, at, &in_memory, s->entry));
}

static uint64_t read_entry(uc_engine *uc, const struct scheme *s, uint64_t at)
{
    uint64_t in_memory = 0;

    OK(uc_mem_read(uc, at, &in_memory, s->entry));
    return LEINT64(in_memory);
}

/* A leaf for the page of ADDRESS, and the entries that lead to it. */
static void map_page(uc_engine *uc, const struct scheme *s, uint64_t address,
                     uint64_t physical, uint64_t permissions)
{
    for (unsigned level = 0; level + 1 < s->levels; level++) {
        write_entry(uc, s, entry_at(s, level, address),
                    (uint64_t)(Tables + (level + 1) * PageSize) >> 2 | Valid);
    }
    write_entry(uc, s, entry_at(s, s->levels - 1, address),
                physical >> 2 | permissions | Valid);
}

/* An engine in supervisor mode that translates by the tables */
static uc_engine *open_with_tables(const struct scheme *s)
{
    /* lw a0, 0(a1); sw a0, 0(a1) */
    static const uint32_t code[] = {0x0005a503, 0x00a5a023};
    const unsigned width = s->entry == 4 ? 31 : 60;
    uint64_t satp = (uint64_t)s->number << width | Tables >> 12, mode = 1;
    uc_engine *uc;

    OK(uc_open(UC_ARCH_RISCV, s->mode, &uc));
    OK(uc_mem_map(uc, Code, PageSize, UC_PROT_ALL));
    OK(uc_mem_map(uc, Tables, 8 * PageSize, UC_PROT_ALL));
    guest_write_le_words(uc, Code, code, sizeof(code) / sizeof(*code));
    write_word(uc, UC_RISCV_REG_SATP, satp, s->mode == UC_MODE_RISCV64);
    write_word(uc, UC_RISCV_REG_PRIV, mode, s->mode == UC_MODE_RISCV64);
    return uc;
}

/* A program finds in the entry of a page that it was read and written. */
static void test_history(void)
{
    for (unsigned i = 0; i < sizeof(schemes) / sizeof(*schemes); i++) {
        const struct scheme *s = &schemes[i];
        const uint64_t places[] = {0x800000, 0x200000000, s->highest};

        for (unsigned k = 0; k < sizeof(places) / sizeof(*places); k++) {
            const uint64_t at = entry_at(s, s->levels - 1, Data);
            const uint64_t entry = places[k] >> 2 | Read | Write | Valid;
            uc_engine *uc = open_with_tables(s);
            uint64_t loaded, stored;

            OK(uc_mem_map(uc, places[k], PageSize, UC_PROT_ALL));
            map_page(uc, s, Data, places[k], Read | Write);
            map_page(uc, s, Code, Code, Read | Execute | Accessed | Dirty);
            write_word(uc, UC_RISCV_REG_A1, Data, s->mode == UC_MODE_RISCV64);
            OK(uc_emu_start(uc, Code, Code + 4, 0, 0));
            loaded = read_entry(uc, s, at);
            OK(uc_emu_start(uc, Code + 4, Code + 8, 0, 0));
            stored = read_entry(uc, s, at);
            TEST_CHECK(loaded == (entry | Accessed) &&
                       stored == (entry | Accessed | Dirty));
            TEST_MSG("scheme %u, a page at %" PRIx64 ": the entry %" PRIx64
                     " after a load and %" PRIx64 " after a store, not %" PRIx64
                     " with the bits for both",
                     s->number, places[k], loaded, stored, entry);
            OK(uc_close(uc));
        }
    }
}

/* An entry of the root is a page of 4 MB to 256 TB. */
static void test_largest_pages(void)
{
    for (unsigned i = 0; i < sizeof(schemes) / sizeof(*schemes); i++) {
        const struct scheme *s = &schemes[i];
        const uint64_t address = 0x2345678;
        const uint32_t expected = 0x600d600d;
        uc_engine *uc = open_with_tables(s);
        uint64_t a0;

        for (uint64_t page = 0; page < 0x3000000;
             page += (uint64_t)1 << (12 + (s->levels - 1) * s->bits)) {
            write_entry(uc, s, entry_at(s, 0, page),
                        page >> 2 | Read | Write | Execute | Accessed | Dirty |
                            Valid);
        }
        OK(uc_mem_map(uc, address & ~(uint64_t)(PageSize - 1), PageSize,
                      UC_PROT_ALL));
        guest_write_le32(uc, address, expected);
        write_word(uc, UC_RISCV_REG_A1, address, s->mode == UC_MODE_RISCV64);
        OK(uc_emu_start(uc, Code, Code + 4, 0, 0));
        a0 = read_word(uc, UC_RISCV_REG_A0);
        TEST_CHECK((uint32_t)a0 == expected);
        TEST_MSG("scheme %u: %x", s->number, (uint32_t)a0);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"history", test_history},
             {"largest_pages", test_largest_pages},
             {NULL, NULL}};
