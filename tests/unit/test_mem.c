/* Modified by NeverD contributors, 2026-12-31: check both ends of a
 * wrapping host access and a miss between valid lookups. */
/* Modified by NeverD contributors, 2026-12-29: select tests by guest ISA. */
/* Modified by NeverD contributors, 2026-12-23: snapshot restores, unmaps and
   copied regions; split MMIO regions. */
#include "unicorn_test.h"

#ifdef UNICORN_HAS_X86
static void test_map_correct(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, 0x40000, 0x1000 * 16, UC_PROT_ALL)); // [0x40000, 0x50000]
    OK(uc_mem_map(uc, 0x60000, 0x1000 * 16, UC_PROT_ALL)); // [0x60000, 0x70000]
    OK(uc_mem_map(uc, 0x20000, 0x1000 * 16, UC_PROT_ALL)); // [0x20000, 0x30000]
    uc_assert_err(UC_ERR_MAP,
                  uc_mem_map(uc, 0x10000, 0x2000 * 16, UC_PROT_ALL));
    uc_assert_err(UC_ERR_MAP,
                  uc_mem_map(uc, 0x25000, 0x1000 * 16, UC_PROT_ALL));
    uc_assert_err(UC_ERR_MAP,
                  uc_mem_map(uc, 0x35000, 0x1000 * 16, UC_PROT_ALL));
    uc_assert_err(UC_ERR_MAP,
                  uc_mem_map(uc, 0x45000, 0x1000 * 16, UC_PROT_ALL));
    uc_assert_err(UC_ERR_MAP,
                  uc_mem_map(uc, 0x55000, 0x2000 * 16, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x35000, 0x5000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x50000, 0x5000, UC_PROT_ALL));

    OK(uc_close(uc));
}

static void test_map_wrapping(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    uc_assert_err(UC_ERR_ARG, uc_mem_map(uc, (~0ll - 0x4000) & ~0xfff, 0x8000,
                                         UC_PROT_ALL));

    OK(uc_close(uc));
}

static void test_mem_protect(void)
{
    uc_engine *qc;
    int r_eax = 0x2000;
    int r_esi = 0xdeadbeef;
    uint32_t mem;
    // add [eax + 4], esi
    char code[] = {0x01, 0x70, 0x04};

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &qc));
    OK(uc_reg_write(qc, UC_X86_REG_EAX, &r_eax));
    OK(uc_reg_write(qc, UC_X86_REG_ESI, &r_esi));
    OK(uc_mem_map(qc, 0x1000, 0x1000, UC_PROT_READ | UC_PROT_EXEC));
    OK(uc_mem_map(qc, 0x2000, 0x1000, UC_PROT_READ));
    OK(uc_mem_protect(qc, 0x2000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(qc, 0x1000, code, sizeof(code)));

    OK(uc_emu_start(qc, 0x1000, 0x1000 + sizeof(code) - 1, 0, 1));
    OK(uc_mem_read(qc, 0x2000 + 4, &mem, 4));

    TEST_CHECK(LEINT32(mem) == 0xdeadbeef);

    OK(uc_close(qc));
}

static void test_memory_protection_without_hooks(void)
{
    static const uint8_t write_then_read[] = {
        0xc6, 0x05, 0xff, 0x20, 0x00, 0x00, 0x55,
        /* mov byte ptr [0x20ff], 0x55 */
        0xa0, 0x00, 0x20, 0x00, 0x00,
        /* mov al, byte ptr [0x2000] */
    };
    static const uint8_t read_then_write[] = {
        0xa0, 0x00, 0x20, 0x00, 0x00,
        /* mov al, byte ptr [0x2000] */
        0xc6, 0x05, 0xff, 0x20, 0x00, 0x00, 0x55,
        /* mov byte ptr [0x20ff], 0x55 */
    };
    static const struct {
        const uint8_t *code;
        size_t code_size;
        uint32_t data_perms;
        uc_err expected_error;
        uint8_t expected_last_byte;
    } cases[] = {
        {write_then_read, sizeof(write_then_read),
         UC_PROT_WRITE | UC_PROT_EXEC, UC_ERR_READ_PROT, 0x55},
        {read_then_write, sizeof(read_then_write), UC_PROT_READ,
         UC_ERR_WRITE_PROT, 0x11},
        {write_then_read, sizeof(write_then_read),
         UC_PROT_READ | UC_PROT_WRITE, UC_ERR_OK, 0x55},
    };
    const uint64_t code_address = 0x1000;
    const uint64_t data_address = 0x2000;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint8_t initial_first_byte = 0x33;
        const uint8_t initial_last_byte = 0x11;
        uint8_t last_byte = 0;
        uc_engine *uc;
        uc_err err;

        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
        OK(uc_mem_map(uc, code_address, 0x1000,
                      UC_PROT_READ | UC_PROT_EXEC));
        OK(uc_mem_map(uc, data_address, 0x1000, cases[i].data_perms));
        OK(uc_mem_write(uc, code_address, cases[i].code,
                        cases[i].code_size));
        OK(uc_mem_write(uc, data_address, &initial_first_byte,
                        sizeof(initial_first_byte)));
        OK(uc_mem_write(uc, data_address + 0xff, &initial_last_byte,
                        sizeof(initial_last_byte)));

        err = uc_emu_start(uc, code_address,
                           code_address + cases[i].code_size, 0, 0);
        TEST_CHECK(err == cases[i].expected_error);
        OK(uc_mem_read(uc, data_address + 0xff, &last_byte,
                       sizeof(last_byte)));
        TEST_CHECK(last_byte == cases[i].expected_last_byte);
        OK(uc_close(uc));
    }
}

static void test_cross_page_read_checks_each_page_permission(void)
{
    static const uint8_t code[] = {
        0xa1, 0xfe, 0x2f, 0x00, 0x00,
        /* mov eax, dword ptr [0x2ffe] */
    };
    static const uint8_t data[] = {0x11, 0x22, 0x33, 0x44};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0x1000, 0x1000,
                  UC_PROT_READ | UC_PROT_EXEC));
    OK(uc_mem_map(uc, 0x2000, 0x1000, UC_PROT_READ));
    OK(uc_mem_map(uc, 0x3000, 0x1000, UC_PROT_WRITE));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code)));
    OK(uc_mem_write(uc, 0x2ffe, data, sizeof(data)));

    uc_assert_err(UC_ERR_READ_PROT,
                  uc_emu_start(uc, 0x1000, 0, 0, 1));

    OK(uc_close(uc));
}

static void test_splitting_mem_unmap(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));

    OK(uc_mem_map(uc, 0x20000, 0x1000, UC_PROT_NONE));
    OK(uc_mem_map(uc, 0x21000, 0x2000, UC_PROT_NONE));

    OK(uc_mem_unmap(uc, 0x21000, 0x1000));

    OK(uc_close(uc));
}

static uint64_t test_splitting_mmio_unmap_read_callback(uc_engine *uc,
                                                        uint64_t offset,
                                                        unsigned size,
                                                        void *user_data)
{
    TEST_CHECK(offset == 4);
    TEST_CHECK(size == 4);

    return 0x19260817;
}

static void test_splitting_mmio_unmap(void)
{
    uc_engine *uc;
    // mov ecx, [0x3004] <-- normal read
    // mov ebx, [0x4004] <-- mmio read
    char code[] = "\x8b\x0d\x04\x30\x00\x00\x8b\x1d\x04\x40\x00\x00";
    int r_ecx, r_ebx;
    int bytes = LEINT32(0xdeadbeef);

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));

    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code) - 1));

    OK(uc_mmio_map(uc, 0x3000, 0x2000, test_splitting_mmio_unmap_read_callback,
                   NULL, NULL, NULL));

    // Map a ram area instead
    OK(uc_mem_unmap(uc, 0x3000, 0x1000));
    OK(uc_mem_map(uc, 0x3000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x3004, &bytes, 4));

    OK(uc_emu_start(uc, 0x1000, 0x1000 + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_X86_REG_ECX, &r_ecx));
    OK(uc_reg_read(uc, UC_X86_REG_EBX, &r_ebx));

    TEST_CHECK(r_ecx == 0xdeadbeef);
    TEST_CHECK(r_ebx == 0x19260817);

    OK(uc_close(uc));
}

static void test_mem_protect_map_ptr(void)
{
    uc_engine *uc;
    uint64_t val = 0x114514;
    uint8_t *data1 = NULL;
    uint8_t *data2 = NULL;
    uint64_t mem;

    data1 = calloc(sizeof(*data1), 0x4000);
    data2 = calloc(sizeof(*data2), 0x2000);

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));

    OK(uc_mem_map_ptr(uc, 0x4000, 0x4000, UC_PROT_ALL, data1));
    OK(uc_mem_unmap(uc, 0x6000, 0x2000));
    OK(uc_mem_map_ptr(uc, 0x6000, 0x2000, UC_PROT_ALL, data2));

    OK(uc_mem_write(uc, 0x6004, &val, 8));
    OK(uc_mem_protect(uc, 0x6000, 0x1000, UC_PROT_READ));
    OK(uc_mem_read(uc, 0x6004, (void *)&mem, 8));

    TEST_CHECK(val == mem);

    OK(uc_close(uc));

    free(data2);
    free(data1);
}

/* Repeatedly divide an allocation, then release its first and last
 * pieces before the remaining ranges. The guest interval may end at
 * 2^64, and an externally supplied buffer may be unaligned. */
static void split_ram_ranges(uint64_t base, bool external)
{
    enum { Page = 4096, Pages = 17, Size = Pages * Page };
    uint8_t *raw = calloc(1, Size + 2);
    uint8_t value;
    uc_engine *uc;
    uc_context *snapshot;
    uc_mem_region *regions;
    uint32_t count;

    TEST_ASSERT(raw != NULL);
    raw[0] = raw[Size + 1] = 0x5a;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    if (external) {
        OK(uc_mem_map_ptr(uc, base, Size, UC_PROT_ALL, raw + 1));
    } else {
        OK(uc_mem_map(uc, base, Size, UC_PROT_ALL));
    }
    for (unsigned i = 0; i < Pages; ++i) {
        value = i + 1;
        OK(uc_mem_write(uc, base + i * Page, &value, 1));
    }
    OK(uc_mem_protect(uc, base + 5 * Page, 8 * Page, UC_PROT_READ));
    OK(uc_mem_protect(uc, base + 6 * Page, 2 * Page, UC_PROT_NONE));
    OK(uc_mem_unmap(uc, base + 9 * Page, 2 * Page));
    OK(uc_mem_unmap(uc, base, Page));
    OK(uc_mem_unmap(uc, base + 16 * Page, Page));
    OK(uc_mem_regions(uc, &regions, &count));
    TEST_CHECK(count == 6);
    if (count == 6) {
        TEST_CHECK(regions[0].begin == base + Page);
        TEST_CHECK(regions[1].perms == UC_PROT_READ);
        TEST_CHECK(regions[2].perms == UC_PROT_NONE);
        TEST_CHECK(regions[3].end == base + 9 * Page - 1);
        TEST_CHECK(regions[4].begin == base + 11 * Page);
        TEST_CHECK(regions[5].end == base + 16 * Page - 1);
    }
    OK(uc_free(regions));
    for (unsigned i = 0; i < Pages; ++i) {
        uint64_t addr = base + i * Page;
        if (i == 0 || i == 9 || i == 10 || i == 16) {
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_mem_read(uc, addr, &value, 1));
        } else {
            OK(uc_mem_read(uc, addr, &value, 1));
            TEST_CHECK(value == i + 1);
        }
    }
    OK(uc_mem_map(uc, base + 9 * Page, 2 * Page, UC_PROT_ALL));
    OK(uc_mem_read(uc, base + 9 * Page, &value, 1));
    TEST_CHECK(value == 0);
    value = 0x78;
    OK(uc_mem_write(uc, base + 6 * Page, &value, 1));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY));
    OK(uc_context_alloc(uc, &snapshot));
    OK(uc_context_save(uc, snapshot));
    value = 0x99;
    OK(uc_mem_write(uc, base + 6 * Page, &value, 1));
    OK(uc_context_restore(uc, snapshot));
    OK(uc_mem_read(uc, base + 6 * Page, &value, 1));
    TEST_CHECK(value == 0x78);
    OK(uc_context_free(snapshot));
    OK(uc_close(uc));
    if (external) {
        TEST_CHECK(raw[1 + 6 * Page] == 0x78 && raw[1 + 9 * Page] == 10);
        TEST_CHECK(raw[0] == 0x5a && raw[Size + 1] == 0x5a);
    }
    free(raw);
}

static void test_split_ram_ranges(void)
{
    for (unsigned i = 0; i < 2; ++i) {
        split_ram_ranges(0x400000, i);
        split_ram_ranges(UINT64_MAX - 17 * 4096 + 1, i);
    }
}

/* Exercise several groups of isolated host pages, including both
 * possible lifetimes of a free slot: reuse and final release. */
static void test_reuse_private_pages(void)
{
    enum { Page = 4096, Count = 193 };
    const uint64_t base = 0x100000;
    const uint8_t zeros[Page] = {0};
    uint8_t bytes[Page];
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    for (unsigned pass = 0; pass < 4; ++pass) {
        for (unsigned j = 0; j < Count; ++j) {
            unsigned i = j * 37 % Count;
            uint64_t addr = base + i * 2 * Page;
            if (pass == 0 || i % 3 != 0) {
                OK(uc_mem_map(uc, addr, Page, UC_PROT_ALL));
                OK(uc_mem_read(uc, addr, bytes, Page));
                TEST_CHECK(!memcmp(bytes, zeros, Page));
                memset(bytes, i + 1, sizeof(bytes));
                OK(uc_mem_write(uc, addr, bytes, Page));
            }
        }
        for (unsigned j = 0; j < Count; ++j) {
            unsigned i = j * 73 % Count;
            uint64_t addr = base + i * 2 * Page;
            OK(uc_mem_read(uc, addr, bytes, Page));
            TEST_CHECK(bytes[0] == i + 1 && bytes[Page - 1] == i + 1);
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_mem_read(uc, addr + Page, bytes, 1));
            if (pass != 3 && i % 3 != 0) {
                OK(uc_mem_unmap(uc, addr, Page));
            }
        }
    }
    OK(uc_close(uc));
}

/* An engine can take over the page pool another engine emptied: its pages
 * read as zero there too, and again after it unmaps and maps them. */
static void test_reuse_pages_across_engines(void)
{
    enum { Page = 4096, Count = 70 };
    const uint64_t base = 0x100000;
    const uint8_t zeros[Page] = {0};
    uint8_t bytes[Page];

    for (unsigned engine = 0; engine < 4; ++engine) {
        uc_engine *uc;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        for (unsigned round = 0; round < 2; ++round) {
            for (unsigned i = 0; i < Count; ++i) {
                uint64_t addr = base + i * 2 * Page;
                OK(uc_mem_map(uc, addr, Page, UC_PROT_ALL));
                OK(uc_mem_read(uc, addr, bytes, Page));
                TEST_CHECK(!memcmp(bytes, zeros, Page));
                TEST_MSG("engine %u, round %u, page %u", engine, round, i);
                memset(bytes, engine * 16 + round * 8 + i + 1, Page);
                OK(uc_mem_write(uc, addr, bytes, Page));
            }
            if (round == 0) {
                for (unsigned i = 0; i < Count; ++i) {
                    OK(uc_mem_unmap(uc, base + i * 2 * Page, Page));
                }
            }
        }
        OK(uc_close(uc));
    }
}

static void test_map_at_the_end(void)
{
    uc_engine *uc;
    uint8_t mem[0x1000];

    memset(mem, 0xff, 0x100);

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));

    OK(uc_mem_map(uc, 0xfffffffffffff000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0xfffffffffffff000, mem, sizeof(mem)));

    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
                  uc_mem_write(uc, 0xffffffffffffff00, mem, sizeof(mem)));
    uc_assert_err(UC_ERR_WRITE_UNMAPPED, uc_mem_write(uc, 0, mem, sizeof(mem)));

    OK(uc_close(uc));
}

static void test_map_wrap(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));

    uc_assert_err(UC_ERR_ARG,
                  uc_mem_map(uc, 0xfffffffffffff000, 0x2000, UC_PROT_ALL));

    OK(uc_close(uc));
}

static void test_map_big_memory(void)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));

#if defined(_WIN32) || defined(__WIN32__) || defined(__WINDOWS__)
    uint64_t requested_size = 0xfffffffffffff000; // assume 4K page size
#else
    long ps = sysconf(_SC_PAGESIZE);
    uint64_t requested_size = (uint64_t)(-ps);
#endif

    uc_assert_err(UC_ERR_NOMEM,
                  uc_mem_map(uc, 0x0, requested_size, UC_PROT_ALL));

    OK(uc_close(uc));
}

static void test_mem_protect_remove_exec_callback(uc_engine *uc, uint64_t addr,
                                                  size_t size, void *data)
{
    uint64_t *p = (uint64_t *)data;
    (*p)++;

    OK(uc_mem_protect(uc, 0x2000, 0x1000, UC_PROT_READ));
}

static void test_mem_protect_remove_exec(void)
{
    uc_engine *uc;
    char code[] = "\x90\xeb\x00\x90";
    uc_hook hk;
    uint64_t called_count = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x2000, 0x1000, UC_PROT_ALL));

    OK(uc_mem_write(uc, 0x1000, code, sizeof(code) - 1));
    OK(uc_hook_add(uc, &hk, UC_HOOK_BLOCK,
                   test_mem_protect_remove_exec_callback, (void *)&called_count,
                   1, 0));

    OK(uc_emu_start(uc, 0x1000, 0x1000 + sizeof(code) - 1, 0, 0));

    TEST_CHECK(called_count == 2);

    OK(uc_close(uc));
}

static uint64_t test_mem_protect_mmio_read_cb(struct uc_struct *uc,
                                              uint64_t addr, unsigned size,
                                              void *user_data)
{
    TEST_CHECK(addr == 0x20); // note, it's not 0x1020

    *(uint64_t *)user_data += 1;
    return 0x114514;
}

static void test_mem_protect_mmio_write_cb(struct uc_struct *uc, uint64_t addr,
                                           unsigned size, uint64_t data,
                                           void *user_data)
{
    TEST_CHECK(false);
    return;
}

static void test_mem_protect_mmio(void)
{
    uc_engine *uc;
    // mov eax, [0x2020]; mov [0x2020], eax
    char code[] = "\xa1\x20\x20\x00\x00\x00\x00\x00\x00\xa3\x20\x20\x00\x00\x00"
                  "\x00\x00\x00";
    uint64_t called = 0;
    uint64_t r_eax;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, 0x8000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x8000, code, sizeof(code) - 1));

    OK(uc_mmio_map(uc, 0x1000, 0x3000, test_mem_protect_mmio_read_cb,
                   (void *)&called, test_mem_protect_mmio_write_cb,
                   (void *)&called));
    OK(uc_mem_protect(uc, 0x2000, 0x1000, UC_PROT_READ));

    uc_assert_err(UC_ERR_WRITE_PROT,
                  uc_emu_start(uc, 0x8000, 0x8000 + sizeof(code) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &r_eax));

    TEST_CHECK(called == 1);
    TEST_CHECK(r_eax == 0x114514);

    OK(uc_close(uc));
}

static void test_snapshot(void)
{
    uc_engine *uc;
    uc_context *c0, *c1;
    uint32_t mem;
    uint8_t code_data;
    // mov eax, [0x2020]; inc eax; mov [0x2020], eax
    char code[] = "\xa1\x20\x20\x00\x00\x00\x00\x00\x00\xff\xc0\xa3\x20\x20\x00"
                  "\x00\x00\x00\x00\x00";

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_context_alloc(uc, &c0));
    OK(uc_context_alloc(uc, &c1));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY));
    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code) - 1));

    OK(uc_mem_map(uc, 0x2000, 0x1000, UC_PROT_ALL));
    OK(uc_context_save(uc, c0));

    OK(uc_emu_start(uc, 0x1000, 0x1000 + sizeof(code) - 1, 0, 0));
    OK(uc_mem_read(uc, 0x2020, &mem, sizeof(mem)));
    TEST_CHECK(LEINT32(mem) == 1);
    OK(uc_context_save(uc, c1));
    OK(uc_emu_start(uc, 0x1000, 0x1000 + sizeof(code) - 1, 0, 0));
    OK(uc_mem_read(uc, 0x2020, &mem, sizeof(mem)));
    TEST_CHECK(LEINT32(mem) == 2);
    OK(uc_context_restore(uc, c1));

    OK(uc_mem_read(uc, 0x2020, &mem, sizeof(mem)));
    TEST_CHECK(LEINT32(mem) == 1);
    OK(uc_context_restore(uc, c0));
    OK(uc_mem_read(uc, 0x2020, &mem, sizeof(mem)));
    TEST_CHECK(LEINT32(mem) == 0);

    OK(uc_mem_read(uc, 0x1000, &code_data, sizeof(code_data)));
    TEST_CHECK(code_data == 0xa1);

    OK(uc_context_free(c0));
    OK(uc_context_free(c1));
    OK(uc_close(uc));
}

static bool test_snapshot_with_vtlb_callback(uc_engine *uc, uint64_t addr,
                                             uc_mem_type type,
                                             uc_tlb_entry *result,
                                             void *user_data)
{
    result->paddr = addr - 0x400000000;
    result->perms = UC_PROT_ALL;
    return true;
}

static void test_snapshot_with_vtlb(void)
{
    uc_engine *uc;
    uc_context *c0, *c1;
    uint32_t mem;
    uc_hook hook;

    // mov eax, [0x2020]; inc eax; mov [0x2020], eax
    char code[] = "\xA1\x20\x20\x00\x00\x04\x00\x00\x00\xFF\xC0\xA3\x20\x20\x00"
                  "\x00\x04\x00\x00\x00";

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));

    // Allocate contexts
    OK(uc_context_alloc(uc, &c0));
    OK(uc_context_alloc(uc, &c1));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY));

    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL,
                   test_snapshot_with_vtlb_callback, NULL, 1, 0));

    // Map physical memory
    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_EXEC | UC_PROT_READ));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code) - 1));
    OK(uc_mem_map(uc, 0x2000, 0x1000, UC_PROT_ALL));

    // Initial context save
    OK(uc_context_save(uc, c0));

    OK(uc_emu_start(uc, 0x400000000 + 0x1000,
                    0x400000000 + 0x1000 + sizeof(code) - 1, 0, 0));
    OK(uc_mem_read(uc, 0x2020, &mem, sizeof(mem)));
    TEST_CHECK(LEINT32(mem) == 1);
    OK(uc_context_save(uc, c1));
    OK(uc_emu_start(uc, 0x400000000 + 0x1000,
                    0x400000000 + 0x1000 + sizeof(code) - 1, 0, 0));
    OK(uc_mem_read(uc, 0x2020, &mem, sizeof(mem)));
    TEST_CHECK(LEINT32(mem) == 2);
    OK(uc_context_restore(uc, c1));
    // TODO check mem
    OK(uc_mem_read(uc, 0x2020, &mem, sizeof(mem)));
    TEST_CHECK(LEINT32(mem) == 1);
    OK(uc_context_restore(uc, c0));
    OK(uc_mem_read(uc, 0x2020, &mem, sizeof(mem)));
    TEST_CHECK(LEINT32(mem) == 0);
    // TODO check mem

    OK(uc_context_free(c0));
    OK(uc_context_free(c1));
    OK(uc_close(uc));
}

static void test_context_snapshot(void)
{
    uc_engine *uc;
    uc_context *ctx;
    uint64_t baseaddr = 0xfffff1000;
    uint64_t offset = 0x10;
    uint64_t tmp = 1;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY | UC_CTL_CONTEXT_CPU));
    OK(uc_mem_map(uc, baseaddr, 0x1000, UC_PROT_ALL));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));

    OK(uc_mem_write(uc, baseaddr + offset, &tmp, sizeof(tmp)));
    OK(uc_mem_read(uc, baseaddr + offset, &tmp, sizeof(tmp)));
    TEST_CHECK(tmp == 1);
    OK(uc_context_restore(uc, ctx));
    OK(uc_mem_read(uc, baseaddr + offset, &tmp, sizeof(tmp)));
    TEST_CHECK(tmp == 0);

    tmp = 2;
    OK(uc_mem_write(uc, baseaddr + offset, &tmp, sizeof(tmp)));
    OK(uc_mem_read(uc, baseaddr + offset, &tmp, sizeof(tmp)));
    TEST_CHECK(tmp == 2);
    OK(uc_context_restore(uc, ctx));
    OK(uc_mem_read(uc, baseaddr + offset, &tmp, sizeof(tmp)));
    TEST_CHECK(tmp == 0);

    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

static void test_snapshot_unmap(void)
{
    uc_engine *uc;
    uc_context *ctx;
    uint64_t tmp;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY | UC_CTL_CONTEXT_CPU));
    OK(uc_mem_map(uc, 0x1000, 0x2000, UC_PROT_ALL));

    tmp = 1;
    OK(uc_mem_write(uc, 0x1000, &tmp, sizeof(tmp)));
    tmp = 2;
    OK(uc_mem_write(uc, 0x2000, &tmp, sizeof(tmp)));

    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));

    uc_assert_err(UC_ERR_ARG, uc_mem_unmap(uc, 0x1000, 0x1000));
    OK(uc_mem_unmap(uc, 0x1000, 0x2000));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_mem_read(uc, 0x1000, &tmp, sizeof(tmp)));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_mem_read(uc, 0x2000, &tmp, sizeof(tmp)));

    OK(uc_context_restore(uc, ctx));
    OK(uc_mem_read(uc, 0x1000, &tmp, sizeof(tmp)));
    TEST_CHECK(tmp == 1);
    OK(uc_mem_read(uc, 0x2000, &tmp, sizeof(tmp)));
    TEST_CHECK(tmp == 2);

    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

static uint64_t test_mmio_split_read(uc_engine *uc, uint64_t offset,
                                     unsigned size, void *user_data)
{
    return offset;
}

static void test_mmio_split_write(uc_engine *uc, uint64_t offset,
                                  unsigned size, uint64_t value,
                                  void *user_data)
{
}

/* An unmap or protect of part of an MMIO region maps its pieces again,
 * which gave each piece the permissions of a new mapping. As in upstream
 * Unicorn, the callbacks see offsets from each piece's start. */
static void test_mmio_split_keeps_perms(void)
{
    static const uint8_t code[] = {0x88, 0x03}; /* mov [rbx], al */
    uc_engine *uc;
    uint32_t value = 0;
    uint64_t rbx = 0x2000;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, 0x100000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x100000, code, sizeof(code)));
    OK(uc_mmio_map(uc, 0x1000, 0x4000, test_mmio_split_read, NULL,
                   test_mmio_split_write, NULL));
    OK(uc_mem_protect(uc, 0x2000, 0x2000, UC_PROT_READ));
    OK(uc_mem_unmap(uc, 0x3000, 0x2000));
    OK(uc_mem_read(uc, 0x2000, &value, sizeof(value)));
    TEST_CHECK(value == 0);
    TEST_MSG("offset %x", value);
    OK(uc_reg_write(uc, UC_X86_REG_RBX, &rbx));
    uc_assert_err(UC_ERR_WRITE_PROT,
                  uc_emu_start(uc, 0x100000, 0x100000 + sizeof(code), 0, 0));
    OK(uc_close(uc));
}

/* A write after a snapshot moves the region into a container, which made
 * its address relative to it: the mapped blocks, sorted by address and
 * searched by halves, lost their order, and a map over the region passed. */
static void test_snapshot_copied_block_order(void)
{
    uc_engine *uc;
    uc_context *ctx;
    uc_mem_region *regions;
    uint32_t count = 0;
    uint64_t tmp = 1;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY | UC_CTL_CONTEXT_CPU));
    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x5000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x9000, 0x1000, UC_PROT_ALL));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    OK(uc_mem_write(uc, 0x5000, &tmp, sizeof(tmp)));
    uc_assert_err(UC_ERR_MAP, uc_mem_map(uc, 0x5000, 0x1000, UC_PROT_ALL));
    uc_assert_err(UC_ERR_MAP, uc_mem_map(uc, 0x4000, 0x2000, UC_PROT_ALL));
    OK(uc_mem_regions(uc, &regions, &count));
    TEST_CHECK(count == 3 && regions[1].begin == 0x5000 &&
               regions[1].end == 0x5fff);
    TEST_MSG("count %u, second %llx-%llx", count,
             (unsigned long long)regions[1].begin,
             (unsigned long long)regions[1].end);
    OK(uc_free(regions));
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* A restore unmapped the regions mapped since the snapshot before it freed
 * the copies: the unmap rebuilt the memory map with a copy in it, which
 * was then freed, and the next access used it. */
static void test_snapshot_restore_frees_copies_first(void)
{
    static const uint8_t code[] = {0x48, 0xff, 0xc0}; /* inc rax */
    uc_engine *uc;
    uc_context *ctx;
    uint64_t rax = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY | UC_CTL_CONTEXT_CPU));
    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code)));
    OK(uc_mem_map(uc, 0x8000, 0x1000, UC_PROT_ALL));
    OK(uc_context_restore(uc, ctx));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
    OK(uc_emu_start(uc, 0x1000, 0x1000 + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
    TEST_CHECK(rax == 1);
    uc_assert_err(UC_ERR_READ_UNMAPPED, uc_mem_read(uc, 0x8000, &rax, 1));
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* A region mapped since the snapshot and unmapped was moved out as an older
 * one is, so a restore brought it back, or failed with UC_ERR_MAP when it
 * had taken the place of an older one. Regions mapped from a pointer since
 * the snapshot stayed after a restore. */
static void test_snapshot_unmap_new_regions(void)
{
    static uint8_t host[0x1000];
    uc_engine *uc;
    uc_context *ctx;
    uint64_t tmp = 7;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY | UC_CTL_CONTEXT_CPU));
    OK(uc_mem_map(uc, 0x1000, 0x3000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x1000, &tmp, sizeof(tmp)));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    OK(uc_mem_map(uc, 0x10000, 0x2000, UC_PROT_ALL));
    OK(uc_mem_unmap(uc, 0x10000, 0x2000));
    OK(uc_mem_unmap(uc, 0x1000, 0x3000));
    OK(uc_mem_map(uc, 0x2000, 0x3000, UC_PROT_ALL));
    OK(uc_mem_unmap(uc, 0x2000, 0x3000));
    OK(uc_mem_map_ptr(uc, 0x20000, sizeof(host), UC_PROT_ALL, host));
    OK(uc_context_restore(uc, ctx));
    uc_assert_err(UC_ERR_READ_UNMAPPED, uc_mem_read(uc, 0x10000, &tmp, 1));
    uc_assert_err(UC_ERR_READ_UNMAPPED, uc_mem_read(uc, 0x4000, &tmp, 1));
    uc_assert_err(UC_ERR_READ_UNMAPPED, uc_mem_read(uc, 0x20000, &tmp, 1));
    tmp = 0;
    OK(uc_mem_read(uc, 0x1000, &tmp, sizeof(tmp)));
    TEST_CHECK(tmp == 7);
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* An unmap took the first subregion of a written region's container as the
 * region mapped first, but that is a copy: the region stayed among the
 * mapped blocks, and the restore found it in its own way. */
static void test_snapshot_unmap_copied_region(void)
{
    uc_engine *uc;
    uc_context *ctx;
    uint64_t tmp = 5;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY | UC_CTL_CONTEXT_CPU));
    OK(uc_mem_map(uc, 0x1000, 0x4000, UC_PROT_ALL));
    OK(uc_mem_write(uc, 0x4000, &tmp, sizeof(tmp)));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    tmp = 6;
    OK(uc_mem_write(uc, 0x4000, &tmp, sizeof(tmp)));
    OK(uc_mem_unmap(uc, 0x1000, 0x4000));
    OK(uc_context_restore(uc, ctx));
    tmp = 0;
    OK(uc_mem_read(uc, 0x4000, &tmp, sizeof(tmp)));
    TEST_CHECK(tmp == 5);
    TEST_MSG("restored %llu", (unsigned long long)tmp);
    uc_assert_err(UC_ERR_MAP, uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* Destroy the cached views before their RAM and MMIO regions, including
 * live copy-on-write pages, displaced mappings and caller-owned aliases. */
static void test_close_mixed_regions(void)
{
    enum { Page = 4096, Blocks = 64 };
    const uint64_t base = 0x10000;
    uint64_t calls = 0;
    uint8_t *data = calloc(1, Page);
    TEST_ASSERT(data != NULL);
    for (unsigned pass = 0; pass < 3; ++pass) {
        uc_engine *uc;
        uc_context *ctx = NULL;
        uint8_t byte = 0x41 + pass;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY | UC_CTL_CONTEXT_CPU));
        for (unsigned i = 0; i < Blocks; ++i) {
            OK(uc_mem_map(uc, base + i * 2 * Page, Page, UC_PROT_ALL));
        }
        OK(uc_mem_map_ptr(uc, 0x1000, Page, UC_PROT_ALL, data));
        OK(uc_mem_map_ptr(uc, 0x3000, Page, UC_PROT_READ, data));
        OK(uc_mem_write(uc, 0x1000, &byte, 1));
        OK(uc_mmio_map(uc, 0x5000, Page, test_mem_protect_mmio_read_cb,
                       &calls, NULL, NULL));
        if (pass) {
            OK(uc_context_alloc(uc, &ctx));
            OK(uc_context_save(uc, ctx));
            OK(uc_mem_write(uc, base, &byte, 1));
            OK(uc_mem_unmap(uc, base + 2 * Page, Page));
            if (pass == 2) {
                OK(uc_context_restore(uc, ctx));
            }
            OK(uc_context_free(ctx));
        }
        OK(uc_close(uc));
        TEST_CHECK(calls == 0);
        TEST_CHECK(data[0] == byte);
    }
    free(data);
}
#endif

static void parts_increment(size_t idx, char parts[3])
{
    if (idx && idx % 3 == 0) {
        if (++parts[2] > '9') {
            parts[2] = '0';
            if (++parts[1] > 'z') {
                parts[1] = 'a';
                if (++parts[0] > 'Z')
                    parts[0] = 'A';
            }
        }
    }
}

// Create a pattern string. It works the same as
// https://github.com/rapid7/metasploit-framework/blob/master/tools/exploit/pattern_create.rb
static void pattern_create(char *buf, size_t len)
{
    char parts[] = {'A', 'a', '0'};
    size_t i;

    for (i = 0; i < len; i++) {
        buf[i] = parts[i % 3];
        parts_increment(i, parts);
    }
}

static bool pattern_verify(const char *buf, size_t len)
{
    char parts[] = {'A', 'a', '0'};
    size_t i;

    for (i = 0; i < len; i++) {
        if (buf[i] != parts[i % 3])
            return false;
        parts_increment(i, parts);
    }

    return true;
}

// Test for reading and writing memory block that are bigger than INT_MAX.
static void test_mem_read_and_write_large_memory_block(void)
{
    uc_engine *uc;
    uint64_t mem_addr = 0x1000000;
    uint64_t mem_size = 0x9f000000;
    char *pmem = NULL;

    if (sizeof(void *) < 8) {
        // Don't perform the test on a 32-bit platforms since we may not have
        // enough memory space.
        return;
    }
    // Android CI/CD services do not have enough memory capacity for this
    // test to work. Executing it will result in a permanent loop with the
    // low memory killer daemon. 
#ifdef __ANDROID__
    return;
#endif 

    /* Keep the original AArch64 coverage in multi-target builds. This
     * test only uses the memory API, so also run it in x86-only builds. */
    if (uc_arch_supported(UC_ARCH_ARM64)) {
        TEST_ASSERT(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc) == UC_ERR_OK);
    } else {
        TEST_ASSERT(uc_open(UC_ARCH_X86, UC_MODE_64, &uc) == UC_ERR_OK);
    }
    OK(uc_mem_map(uc, mem_addr, mem_size, UC_PROT_ALL));

    pmem = malloc(mem_size);
    if (TEST_CHECK(pmem != NULL)) {
        pattern_create(pmem, mem_size);

        OK(uc_mem_write(uc, mem_addr, pmem, mem_size));
        memset(pmem, 'a', mem_size);
        OK(uc_mem_read(uc, mem_addr, pmem, mem_size));
        TEST_CHECK(pattern_verify(pmem, mem_size));
        free(pmem);
    }

    OK(uc_mem_unmap(uc, mem_addr, mem_size));
    OK(uc_close(uc));
}

#ifdef UNICORN_HAS_X86
static bool test_v2p_tlb_fill(uc_engine *uc, uint64_t addr, uc_mem_type type,
                               uc_tlb_entry *result, void *user_data)               
{
    if (type != UC_MEM_READ)
        return false;
    result->paddr = addr;
    result->perms = UC_PROT_READ;
    return true;
}

static void test_virtual_to_physical(void)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t res;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, test_v2p_tlb_fill, NULL, 1, 0));

    OK(uc_vmem_translate(uc, 0x1000, UC_PROT_READ, &res));
    uc_assert_err(UC_ERR_WRITE_PROT,
                  uc_vmem_translate(uc, 0x1000, UC_PROT_WRITE, &res));
    OK(uc_close(uc));
}

static bool test_virtual_write_tlb_fill(uc_engine *uc, uint64_t addr, uc_mem_type type,
                                        uc_tlb_entry *result, void *user_data)
{
    if (addr < 0x1000)
        return false;
    result->paddr = addr - 0x1000;
    result->perms = UC_PROT_ALL;
    return true;
}

static void test_virtual_write(void)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t rax = 21;
    uint64_t res = 0;
    /*
     * mov rax, [0x2000]
     */
    char code[] = { 0x48, 0x8B, 0x04, 0x25, 0x00, 0x20, 0x00, 0x00 };

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, test_virtual_write_tlb_fill, NULL, 1, 0));
    OK(uc_mem_map(uc, 0x0, 0x2000, UC_PROT_ALL));

    OK(uc_vmem_write(uc, 0x1000, UC_PROT_EXEC, code, sizeof(code)));
    OK(uc_vmem_write(uc, 0x2000, UC_PROT_READ, &rax, sizeof(rax)));

    OK(uc_emu_start(uc, 0x1000, 0x1000 + sizeof(code), 0, 1));
    OK(uc_reg_read(uc, UC_X86_REG_RAX, &res));
    TEST_CHECK(rax == res);

    OK(uc_close(uc));
}

// Regression test for issue #2321. With two legal mappings (top page and
// page 0), an address+size that wraps used to let check_mem_area() walk
// from the top of the address space back to 0 and treat the wrapping
// range as fully mapped. uc_mem_read then memcpy'd 0x2000 bytes into a
// 0x1000 buffer; uc_mem_unmap silently dropped both regions. After the
// fix, check_mem_area() rejects the wrap up front so the four entry
// points fall back to their existing not-mapped error codes.
static void test_mem_addr_size_wraparound(void)
{
    uc_engine *uc;
    const uint8_t high = 0x47, low = 0x28;
    uint8_t buf[0x2000];

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, 0,                     0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0xFFFFFFFFFFFFF000ULL, 0x1000, UC_PROT_ALL));

    OK(uc_mem_write(uc, UINT64_MAX, &high, 1));
    OK(uc_mem_write(uc, 0, &low, 1));

    memset(buf, 0xa5, sizeof(buf));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
        uc_mem_read(uc, 0xFFFFFFFFFFFFF000ULL, buf, 0x2000));
    TEST_CHECK(buf[0xfff] == 0xa5 && buf[0x1000] == 0xa5);
    uc_assert_err(UC_ERR_WRITE_UNMAPPED,
        uc_mem_write(uc, 0xFFFFFFFFFFFFF000ULL, buf, 0x2000));
    uc_assert_err(UC_ERR_NOMEM,
        uc_mem_unmap(uc, 0xFFFFFFFFFFFFF000ULL, 0x2000));
    uc_assert_err(UC_ERR_NOMEM,
        uc_mem_protect(uc, 0xFFFFFFFFFFFFF000ULL, 0x2000, UC_PROT_READ));

    // The non-wrapping single-page case must still work for both regions.
    OK(uc_mem_read(uc, 0xFFFFFFFFFFFFF000ULL, buf, 0x1000));
    TEST_CHECK(buf[0xfff] == high);

    /* An unmapped lookup between hits must not hide either page. */
    uc_assert_err(UC_ERR_READ_UNMAPPED, uc_mem_read(uc, 0x1000, buf, 1));
    OK(uc_mem_read(uc, 0, buf, 0x1000));
    TEST_CHECK(buf[0] == low);
    OK(uc_mem_read(uc, UINT64_MAX, buf, 1));
    TEST_CHECK(buf[0] == high);

    OK(uc_close(uc));
}

/* SMC test: verifies that a store which overwrites code on
 * the same page invalidates any cached TBs translated from that
 * page, so subsequent execution sees the new instructions.
 */
static void test_smc(void)
{
    uc_engine *uc;
    uint64_t r_rax;
    uint64_t r_rsp;

    char code[] = (                    // 00: do_inc_dec:
        "\x48\xff\xc0"                 // 00:    inc %rax
        "\xc3"                         // 03:    ret
        "\xe8\xf7\xff\xff\xff"         // 04: call do_inc_dec
        "\xc6\x05\xf2\xff\xff\xff\xc8" // 09: movb $0xc8, -0xe(%rip)
        "\xe8\xeb\xff\xff\xff"         // 16: call do_inc_dec
    );

    r_rax = 0x1234;
    r_rsp = 0x5000;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map  (uc, 0x0,    0x1000, UC_PROT_ALL));                // text
    OK(uc_mem_map  (uc, 0x4000, 0x1000, UC_PROT_READ|UC_PROT_WRITE)); // stack
    OK(uc_mem_write(uc, 0x0,    code,   sizeof(code)-1));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &r_rax));
    OK(uc_reg_write(uc, UC_X86_REG_RSP, &r_rsp));
    OK(uc_emu_start(uc, 0x4, sizeof(code)-1, 0, 0));

    OK(uc_reg_read(uc, UC_X86_REG_RAX, &r_rax));
    OK(uc_mem_read(uc, 0x0, code, sizeof(code)-1));
    TEST_CHECK(r_rax == 0x1234);
    TEST_CHECK((code[2] & 0xFF) == 0xC8);

    OK(uc_close(uc));
}

/*
 * Ensures that a code section initially as RW, if marked later as RX
 * still works as expected
 */
static void test_tlbdirty_exec(void)
{
    uc_engine *uc;
    uint32_t eax;

    char code[] = ("\x40"); // inc eax
    eax = 41;
    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_reg_write  (uc, UC_X86_REG_EAX, &eax));
    OK(uc_mem_map    (uc, 0x0, 0x1000, UC_PROT_READ|UC_PROT_WRITE));
    OK(uc_mem_write  (uc, 0x0, code,   sizeof(code)-1));
    OK(uc_mem_protect(uc, 0x0, 0x1000, UC_PROT_READ|UC_PROT_EXEC));
    OK(uc_emu_start  (uc, 0x0, sizeof(code)-1, 0, 0));

    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 42);

    OK(uc_close(uc));
}

/*
 * Ensures that an already cached TLB entry (and TB) is refreshed whenever
 * there is a protection change mid-execution.
 */
static void test_smc2_callback(uc_engine *uc, uint64_t addr, size_t size,
                               void *data)
{
    /* set executable flag _after_ page was already accessed, MMU set */
    OK(uc_mem_protect(uc, 0x2000, 0x1000,
                      UC_PROT_READ | UC_PROT_WRITE | UC_PROT_EXEC));
}

/* this is only a dummy callback */
static void test_smc2_dummy_callback(uc_engine *uc, uc_mem_type type,
                                     uint64_t address, int size, int64_t value,
                                     void *user_data)
{
}

static void test_smc2(void)
{
    uc_engine *uc;
    uc_hook hk;
    uint32_t r_eax, r_ecx;
    uint32_t r_esp;

    char code_func[] = "\x90\x90\x90\x90"     // 0x2000: nop nop nop nop
                       "\x90\x90\x90\x90"     // 0x2004: nop nop nop nop
                       "\xB8\x78\x56\x34\x12" // 0x2008: mov eax, 0x12345678
                       "\xC3";                // 0x200d: ret
    char code_main[] =
        // access function page w/o exec bit set
        "\xC6\x05\xff\x20\x00\x00\x55" // 0:  mov byte ptr [0x20ff],0x55

        // meanwhile code hook sets exec bit on page 0x2000
        "\xB8\x00\x20\x00\x00" // 7:  mov eax,0x2000
        "\xFF\xD0"             // 12: call eax
        "\x89\xC1"             // 14: mov ecx,eax

        // rewrite function
        "\xC6\x05\x0c\x20\x00\x00\x55" // 16: mov byte ptr [0x200c],0x55
        "\xB8\x00\x20\x00\x00"         // 23: mov eax,0x2000
        "\xFF\xD0";                    // 28: call eax

    r_esp = 0x5000;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_reg_write(uc, UC_X86_REG_ESP, &r_esp));
    // text
    OK(uc_mem_map(uc, 0x0, 0x1000, UC_PROT_ALL));
    // stack
    OK(uc_mem_map(uc, 0x4000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    // another text
    OK(uc_mem_map(uc, 0x2000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));

    // Callback to set page to RWX.
    OK(uc_hook_add(uc, &hk, UC_HOOK_CODE, test_smc2_callback, NULL, 7, 8));

    // Install dummy mem write hook so that tlb_reset_dirty_by_vaddr() will not
    // be called in tb_gen_code()
    OK(uc_hook_add(uc, &hk, UC_HOOK_MEM_WRITE, test_smc2_dummy_callback, NULL,
                   1, 0));

    OK(uc_mem_write(uc, 0x2000, code_func, sizeof(code_func) - 1));
    OK(uc_mem_write(uc, 0x0, code_main, sizeof(code_main) - 1));
    OK(uc_emu_start(uc, 0x0, sizeof(code_main) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_X86_REG_EAX, &r_eax));
    OK(uc_reg_read(uc, UC_X86_REG_ECX, &r_ecx));

    TEST_CHECK(r_eax == 0x55345678);
    TEST_CHECK(r_ecx == 0x12345678);

    OK(uc_close(uc));
}

static bool test_mem_protect_add_exec_fetch_prot_cb(uc_engine *uc,
                                                    uc_mem_type type,
                                                    uint64_t address, int size,
                                                    int64_t value,
                                                    void *user_data)
{
    OK(uc_mem_protect(uc, address & ~0xfffULL, 0x1000, UC_PROT_ALL));
    return true;
}

static void test_mem_protect_add_exec_fetch_prot(void)
{
    uc_engine *uc;
    uc_hook hk;
    char code[] = "\x40\x40\x40"; // inc eax; inc eax; inc eax
    uint32_t r_eax = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code) - 1));
    OK(uc_hook_add(uc, &hk, UC_HOOK_MEM_FETCH_PROT,
                   test_mem_protect_add_exec_fetch_prot_cb, NULL, 1, 0));

    // Making the page executable from the hook must not break the fetch that
    // triggered it.
    OK(uc_emu_start(uc, 0x1000, 0x1000 + sizeof(code) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &r_eax));
    TEST_CHECK(r_eax == 3);

    OK(uc_close(uc));
}

static void test_mem_protect_add_exec_mem_write_cb(uc_engine *uc,
                                                   uc_mem_type type,
                                                   uint64_t address, int size,
                                                   int64_t value,
                                                   void *user_data)
{
    OK(uc_mem_protect(uc, address & ~0xfffULL, 0x1000, UC_PROT_ALL));
}

static void test_mem_protect_add_exec_mem_write(void)
{
    uc_engine *uc;
    uc_hook hk;
    // mov dword ptr [0x2010], 0x41414141
    char code[] = "\xc7\x05\x10\x20\x00\x00\x41\x41\x41\x41";
    uint32_t val = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, 0x2000, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, 0x1000, code, sizeof(code) - 1));
    OK(uc_hook_add(uc, &hk, UC_HOOK_MEM_WRITE,
                   test_mem_protect_add_exec_mem_write_cb, NULL, 0x2000,
                   0x2fff));

    // Making the page executable from the hook must not break the store that
    // triggered it.
    OK(uc_emu_start(uc, 0x1000, 0x1000 + sizeof(code) - 1, 0, 0));
    OK(uc_mem_read(uc, 0x2010, &val, sizeof(val)));
    TEST_CHECK(val == 0x41414141);

    OK(uc_close(uc));
}
#endif

TEST_LIST = {
#ifdef UNICORN_HAS_X86
             {"test_map_correct", test_map_correct},
             {"test_mmio_split_keeps_perms", test_mmio_split_keeps_perms},
             {"test_snapshot_copied_block_order", test_snapshot_copied_block_order},
             {"test_snapshot_restore_frees_copies_first",
              test_snapshot_restore_frees_copies_first},
             {"test_snapshot_unmap_new_regions", test_snapshot_unmap_new_regions},
             {"test_snapshot_unmap_copied_region", test_snapshot_unmap_copied_region},
             {"test_reuse_pages_across_engines", test_reuse_pages_across_engines},
             {"test_map_wrapping", test_map_wrapping},
             {"test_mem_protect", test_mem_protect},
             {"test_memory_protection_without_hooks",
              test_memory_protection_without_hooks},
             {"test_cross_page_read_checks_each_page_permission",
              test_cross_page_read_checks_each_page_permission},
             {"test_splitting_mem_unmap", test_splitting_mem_unmap},
             {"test_splitting_mmio_unmap", test_splitting_mmio_unmap},
             {"test_mem_protect_map_ptr", test_mem_protect_map_ptr},
             {"test_map_at_the_end", test_map_at_the_end},
             {"test_reuse_private_pages", test_reuse_private_pages},
             {"test_split_ram_ranges", test_split_ram_ranges},
             {"test_map_wrap", test_map_wrap},
             {"test_map_big_memory", test_map_big_memory},
             {"test_mem_protect_remove_exec", test_mem_protect_remove_exec},
             {"test_mem_protect_mmio", test_mem_protect_mmio},
             {"test_snapshot", test_snapshot},
             {"test_snapshot_with_vtlb", test_snapshot_with_vtlb},
             {"test_context_snapshot", test_context_snapshot},
             {"test_snapshot_unmap", test_snapshot_unmap},
             {"test_close_mixed_regions", test_close_mixed_regions},
#endif
             {"test_mem_read_and_write_large_memory_block",
              test_mem_read_and_write_large_memory_block},
#ifdef UNICORN_HAS_X86
             {"test_virtual_to_physical", test_virtual_to_physical},
             {"test_virtual_write", test_virtual_write},
             {"test_mem_addr_size_wraparound", test_mem_addr_size_wraparound},
             {"test_smc", test_smc},
             {"test_tlbdirty_exec", test_tlbdirty_exec},
             {"test_smc2", test_smc2},
             {"test_mem_protect_add_exec_fetch_prot",
              test_mem_protect_add_exec_fetch_prot},
             {"test_mem_protect_add_exec_mem_write",
              test_mem_protect_add_exec_mem_write},
#endif
             {NULL, NULL}};
