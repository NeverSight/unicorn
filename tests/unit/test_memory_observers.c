/* SPDX-License-Identifier: GPL-2.0-or-later
 * Modified by NeverD contributors, 2026-12-30: identity data translations.
 * Data hooks must match the current physical page even for cached code.
 */
#include "unicorn_test.h"
#include <string.h>

enum { Code = 0x1000, Data = 0x4000, Alias = 0x8000, Page = 0x1000 };

struct events {
    uint64_t watched;
    unsigned reads, writes, read_after, write_after;
    uint32_t loaded, stored;
};

static void observe(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                    int64_t value, void *opaque)
{
    struct events *e = opaque;
    uint64_t pc = 0;
    OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
    TEST_CHECK(address == e->watched);
    TEST_CHECK(size == 4);
    switch (type) {
    case UC_MEM_READ:
        TEST_CHECK(pc == Code);
        e->reads++;
        break;
    case UC_MEM_READ_AFTER:
        TEST_CHECK(pc == Code);
        e->read_after++;
        e->loaded = (uint32_t)value;
        break;
    case UC_MEM_WRITE:
        TEST_CHECK(pc == Code + 4);
        e->writes++;
        break;
    case UC_MEM_WRITE_AFTER:
        TEST_CHECK(pc == Code + 4);
        e->write_after++;
        e->stored = (uint32_t)value;
        break;
    default:
        TEST_CHECK(false);
    }
}

static bool alias_page(uc_engine *uc, uint64_t page, uc_mem_type type,
                       uc_tlb_entry *entry, void *opaque)
{
    if (page == Alias || page == Alias + Page) {
        ++*(unsigned *)opaque;
    }
    entry->paddr = page >= Alias ? page - Alias + Data : page;
    entry->perms = UC_PROT_ALL;
    return true;
}

/* A provider installed after the first access must see the next one.
 * Exercise both a repeated access and a change of direction on that page. */
static void check_data_provider(bool another_page)
{
    const uc_prot perms[] = {UC_PROT_READ, UC_PROT_WRITE};
    for (unsigned first = 0; first < 2; ++first) {
        for (unsigned next = 0; next < 2; ++next) {
            uc_engine *uc;
            uc_hook hook;
            unsigned fills = 0;
            uint64_t phys = 0;
            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
            OK(uc_mem_map(uc, Alias, Page, UC_PROT_ALL));
            if (another_page) {
                uc_hook other;
                OK(uc_hook_add(uc, &other, UC_HOOK_TLB_FILL, alias_page, &fills,
                               Alias + Page, Alias + 2 * Page - 1));
            }
            OK(uc_vmem_translate(uc, Alias + 7, perms[first], &phys));
            TEST_CHECK(phys == Alias + 7);
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, alias_page, &fills,
                           Alias, Alias + Page - 1));
            OK(uc_vmem_translate(uc, Alias + 9, perms[next], &phys));
            TEST_CHECK(phys == Data + 9);
            TEST_CHECK(fills == 1);

            OK(uc_hook_del(uc, hook));
            OK(uc_vmem_translate(uc, Alias + 11, perms[next], &phys));
            TEST_CHECK(phys == Alias + 11);
            TEST_CHECK(fills == 1);
            OK(uc_close(uc));
        }
    }
}

static void test_late_data_provider(void)
{
    check_data_provider(false);
    check_data_provider(true);
}

/* A cached identity mapping does not grant access to the underlying RAM. */
static void test_identity_data_permissions(void)
{
    /* mov al,[rdi] / mov [rdi],cl */
    const uint8_t code[] = {0x8a, 0x07, 0x88, 0x0f};
    for (unsigned write = 0; write < 2; ++write) {
        uc_engine *uc;
        uint64_t ptr = Data + Page - 1;
        uint8_t value = 7, replacement = 9;
        uint64_t allowed = write ? Code + 2 : Code;
        uint64_t denied = write ? Code : Code + 2;
        uc_err fault = write ? UC_ERR_READ_PROT : UC_ERR_WRITE_PROT;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, write ? UC_PROT_WRITE : UC_PROT_READ));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_mem_write(uc, ptr, &value, sizeof(value)));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
        OK(uc_reg_write(uc, UC_X86_REG_CL, &replacement));
        OK(uc_emu_start(uc, allowed, allowed + 2, 0, 0));
        uc_assert_err(fault, uc_emu_start(uc, denied, denied + 2, 0, 0));
        OK(uc_mem_read(uc, ptr, &value, sizeof(value)));
        TEST_CHECK(value == (write ? replacement : 7));
        OK(uc_close(uc));
    }
}

/* Reuse one virtual PC with different physical pages. The page used
 * to key a translation must belong to one live RAM block only. */
static bool select_code(uc_engine *uc, uint64_t page, uc_mem_type type,
                        uc_tlb_entry *entry, void *opaque)
{
    if (page != Code) {
        return false;
    }
    entry->paddr = *(const uint64_t *)opaque;
    entry->perms = UC_PROT_ALL;
    return true;
}

static void test_mixed_ram_offsets(void)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t selected = Data;
    uint8_t code[Page] = {
        0x2e, 0xb8, 1, 0, 0, 0, /* mov eax,1 via TCG */
        0xeb, 1, 0xcc,           /* jmp over int3 */
    };

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, select_code, &selected, 1, 0));
    OK(uc_mem_map(uc, 0, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Data, code, 9));
    code[2] = 2;
    OK(uc_mem_map_ptr(uc, Alias, Page, UC_PROT_ALL, code));

    for (unsigned round = 0; round < 3; ++round) {
        if (round) {
            OK(uc_mem_unmap(uc, Alias, Page));
            ++code[2];
            OK(uc_mem_map_ptr(uc, Alias, Page, UC_PROT_ALL, code));
        }
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t value = 0;
            selected = i & 1 ? Alias : Data;
            OK(uc_ctl_flush_tlb(uc));
            OK(uc_emu_start(uc, Code, Code + 9, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
            TEST_CHECK(value == (i & 1 ? code[2] : 1));
            TEST_MSG("round=%u page=%llx value=%u", round,
                     (unsigned long long)selected, value);
        }
    }
    OK(uc_close(uc));
}

/* Fill multiple virtual jump-cache groups from two physical banks.
 * Include entries populated through the explicit cache API as well as
 * the normal miss and lookup paths. */
static bool select_bank(uc_engine *uc, uint64_t page, uc_mem_type type,
                        uc_tlb_entry *entry, void *opaque)
{
    entry->paddr = *(const uint64_t *)opaque + page;
    entry->perms = UC_PROT_ALL;
    return true;
}

static void test_tlb_flush_across_code_pages(void)
{
    enum { Pages = 64, BankSize = Pages * Page };
    uint64_t bank = 0;
    uc_engine *uc;
    uc_hook hook;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, select_bank, &bank, 1, 0));
    OK(uc_mem_map(uc, 0, 2 * BankSize, UC_PROT_ALL));
    for (unsigned i = 0; i < 2 * Pages; ++i) {
        uint8_t code[] = {0x2e, 0xb8, i + 1, 0, 0, 0, 0xeb, 1, 0xcc};
        OK(uc_mem_write(uc, i * Page, code, sizeof(code)));
    }

    for (unsigned pass = 0; pass < 6; ++pass) {
        bank = (pass & 1) * BankSize;
        if (pass == 3) {
            OK(uc_ctl_flush_tb(uc));
        }
        OK(uc_ctl_flush_tlb(uc));
        for (unsigned i = 0; i < Pages; ++i) {
            uint64_t pc = i * Page;
            uint32_t result = 0;
            if ((pass + i) % 3 == 0) {
                uc_tb tb;
                OK(uc_ctl_request_cache(uc, pc, &tb));
                TEST_CHECK(tb.pc == pc);
            }
            OK(uc_emu_start(uc, pc, pc + 9, 0, 0));
            OK(uc_reg_read(uc, UC_X86_REG_EAX, &result));
            TEST_CHECK(result == bank / Page + i + 1);
        }
    }
    OK(uc_close(uc));
}

struct initial_translation {
    uint64_t first;
    uc_prot permission;
    unsigned fills;
};

static bool translate_first(uc_engine *uc, uint64_t page, uc_mem_type type,
                            uc_tlb_entry *entry, void *opaque)
{
    struct initial_translation *t = opaque;
    if (page == t->first) {
        ++t->fills;
        entry->paddr = Data;
        entry->perms = t->permission;
    } else {
        entry->paddr = Data + Page;
        entry->perms = UC_PROT_ALL;
    }
    return true;
}

/* Populate one read-only, write-only or execute-only entry, then fill a
 * second page. Cover slot zero, another slot and a direct-map collision.
 * A retained translation must not repeat the user's fill callback. */
static void test_first_translation(void)
{
    static const uc_prot perms[] = {UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC};
    for (unsigned p = 0; p < sizeof(perms) / sizeof(perms[0]); ++p) {
        for (unsigned test = 0; test < 3; ++test) {
            uc_engine *uc;
            uc_hook hook;
            struct initial_translation t = {
                test ? Alias : 0x100000, perms[p], 0,
            };
            uint64_t second = t.first + (test == 2 ? 0x100000 : Page);
            uint64_t phys = 0;
            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, translate_first,
                           &t, 1, 0));
            OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_ALL));
            for (unsigned pass = 1; pass <= 2; ++pass) {
                OK(uc_vmem_translate(uc, t.first + 7, perms[p], &phys));
                TEST_CHECK(phys == Data + 7);
                OK(uc_vmem_translate(uc, second + 11, UC_PROT_READ, &phys));
                TEST_CHECK(phys == Data + Page + 11);
                OK(uc_vmem_translate(uc, t.first + 19, perms[p], &phys));
                TEST_CHECK(phys == Data + 19);
                TEST_CHECK(t.fills == pass);
                TEST_MSG("permission=%d case=%u fills=%u", perms[p], test,
                         t.fills);
                OK(uc_ctl_flush_tlb(uc));
            }
            OK(uc_close(uc));
        }
    }
}

static void run_cached_access(unsigned offset, bool alias, int hooks)
{
    /* mov eax,[rdi] / inc eax / mov [rdi],eax / jmp over int3.
     * Keep the exit separate so exit invalidation leaves the body cached. */
    static const uint8_t code[] = {0x8b, 0x07, 0xff, 0xc0, 0x89,
                                   0x07, 0xeb, 0x01, 0xcc};
    uc_engine *uc;
    uc_hook mapping, observer;
    struct events e = {0};
    uint64_t ptr = (alias ? Alias : Data) + offset;
    uint32_t actual = 0;
    unsigned fills = 0;
    e.watched = Data + offset;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    if (alias) {
        OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
        OK(uc_hook_add(uc, &mapping, UC_HOOK_TLB_FILL, alias_page, &fills, 1,
                       0));
    }
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    if (alias) {
        /* Displace the data translation into the victim cache. */
        uint64_t phys;
        OK(uc_vmem_translate(uc, Alias + 0x100000, UC_PROT_READ, &phys));
    }
    unsigned warm_fills = fills;
    OK(uc_hook_add(uc, &observer, hooks, observe, &e, e.watched, e.watched));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    OK(uc_hook_del(uc, observer));
    OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
    TEST_CHECK(fills == warm_fills);
    TEST_CHECK(e.reads == !!(hooks & UC_HOOK_MEM_READ));
    TEST_CHECK(e.writes == !!(hooks & UC_HOOK_MEM_WRITE));
    TEST_CHECK(e.read_after == !!(hooks & UC_HOOK_MEM_READ_AFTER));
    TEST_CHECK(e.write_after == !!(hooks & UC_HOOK_MEM_WRITE_AFTER));
    if (hooks & UC_HOOK_MEM_READ_AFTER)
        TEST_CHECK(e.loaded == 1);
    if (hooks & UC_HOOK_MEM_WRITE_AFTER)
        TEST_CHECK(e.stored == 2);
    OK(uc_mem_read(uc, e.watched, &actual, sizeof(actual)));
    TEST_CHECK(LEINT32(actual) == 3);
    OK(uc_close(uc));
}

static void test_cached_data_hooks(void)
{
    const int types[] = {UC_HOOK_MEM_READ, UC_HOOK_MEM_READ_AFTER,
                         UC_HOOK_MEM_WRITE, UC_HOOK_MEM_WRITE_AFTER,
                         UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE |
                             UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER};
    for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        run_cached_access(0, false, types[i]);
        run_cached_access(0x1a1, false, types[i]);
        run_cached_access(Page - 4, true, types[i]);
        run_cached_access(Page - 1, true, types[i]);
    }
}

/* A writable virtual alias can already be in the TLB when the executable
 * mapping of the same RAM page gets its first translated block. */
static bool split_permissions(uc_engine *uc, uint64_t page, uc_mem_type type,
                              uc_tlb_entry *entry, void *opaque)
{
    unsigned *fills = opaque;
    if (page == Alias) {
        ++*fills;
        entry->paddr = Data;
        entry->perms = UC_PROT_READ | UC_PROT_WRITE;
    } else {
        entry->paddr = page;
        entry->perms = UC_PROT_READ | UC_PROT_EXEC;
    }
    return true;
}

static void test_writable_alias(void)
{
    /* mov [rdi],eax / jmp over int3 */
    static const uint8_t writer[] = {0x89, 0x07, 0xeb, 1, 0xcc};
    /* mov eax,imm32 / jmp over int3 */
    static const uint8_t target[] = {0xb8, 0, 0, 0, 0, 0xeb, 1, 0xcc};
    uc_engine *uc;
    uc_hook mapping;
    uint64_t ptr = Alias + 0x101;
    unsigned fills = 0;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_hook_add(uc, &mapping, UC_HOOK_TLB_FILL, split_permissions, &fills, 1,
                   0));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, writer, sizeof(writer)));
    OK(uc_mem_write(uc, Data + 0x100, target, sizeof(target)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    for (uint32_t expected = 1; expected <= 4; ++expected) {
        uint32_t value = 0;
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &expected));
        OK(uc_emu_start(uc, Code, Code + sizeof(writer), 0, 0));
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &value));
        OK(uc_emu_start(uc, Data + 0x100, Data + 0x100 + sizeof(target), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
        TEST_CHECK(value == expected);
        TEST_MSG("expected %u, got %u", expected, value);
    }
    TEST_CHECK(fills == 1);
    OK(uc_close(uc));
}

static void unexpected_block(uc_engine *uc, uint64_t pc, uint32_t size,
                             void *opaque)
{
    TEST_CHECK(false);
}

/* Two guest physical mappings can share the same external RAM. Prime
 * both translations, then change code through the writable mapping. */
static void external_alias(bool late, unsigned skew, bool split)
{
    static const uint8_t writer[] = {0x89, 0x07, 0xeb, 1, 0xcc};
    static const uint8_t target[] = {0xb8, 0, 0, 0, 0, 0xeb, 1, 0xcc};
    uint8_t storage[2 * Page + 8] = {0};
    uc_engine *uc;
    uc_hook hook;
    uint64_t pc = Data + 0x100;
    unsigned size = split ? 2 * Page : Page;
    uint64_t ptr = Alias + 0x101 - skew;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map_ptr(uc, Data, size, UC_PROT_READ | UC_PROT_EXEC, storage));
    OK(uc_mem_write(uc, Code, writer, sizeof(writer)));
    OK(uc_mem_write(uc, pc, target, sizeof(target)));
    /* Keep the target on the translator to detect stale code immediately. */
    OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, unexpected_block, NULL, Alias,
                   Alias));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    if (late) {
        OK(uc_emu_start(uc, pc, pc + sizeof(target), 0, 0));
    }
    OK(uc_mem_map_ptr(uc, Alias, size, UC_PROT_READ | UC_PROT_WRITE,
                      storage + skew));
    if (split) {
        /* Retire different pieces of both mappings. The surviving bytes
         * must still invalidate each other, including skewed overlap. */
        OK(uc_mem_protect(uc, Data + Page, Page, UC_PROT_READ));
        OK(uc_mem_unmap(uc, Alias + Page, Page));
    }
    for (uint32_t expected = 1; expected < 5; ++expected) {
        uint32_t value = 0;
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &expected));
        OK(uc_emu_start(uc, Code, Code + sizeof(writer), 0, 0));
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &value));
        OK(uc_emu_start(uc, pc, pc + sizeof(target), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
        TEST_CHECK(value == expected);
        TEST_MSG("late %d, offset %u, expected %u, got %u", late, skew,
                 expected, value);
    }
    /* Between runs the host can also update an immediate through either
     * mapping. Exercise both the writable alias and the RX mapping. */
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t next = 17 + i;
        uint32_t value = 0;
        OK(uc_mem_write(uc, i ? pc + 1 : ptr, &next, 1));
        OK(uc_emu_start(uc, pc, pc + sizeof(target), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
        TEST_CHECK(value == next);
        TEST_MSG("late %d, offset %u, mapping %u, got %u", late, skew, i,
                 value);
    }
    OK(uc_close(uc));
}

/* An aligned word in the writer can cross a page or a code bitmap word
 * in the other mapping. Repeated unrelated writes exercise bitmap lookup. */
static void external_alias_boundary(unsigned offset)
{
    static const uint8_t writer[] = {0x89, 0x07, 0xeb, 1, 0xcc};
    static const uint8_t target[] = {0xb8, 1, 0, 0, 0, 0xeb, 1, 0xcc};
    uint8_t storage[2 * Page + 3] = {0};
    uc_engine *uc;
    uc_hook hook;
    uint64_t pc = Data + Page + offset;
    uint64_t ptr = Alias + Page + 128;
    uint32_t value = 0x0037b800;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map_ptr(uc, Data, 2 * Page, UC_PROT_READ | UC_PROT_EXEC,
                      storage));
    OK(uc_mem_map_ptr(uc, Alias, 2 * Page, UC_PROT_READ | UC_PROT_WRITE,
                      storage + 3));
    OK(uc_mem_write(uc, Code, writer, sizeof(writer)));
    OK(uc_mem_write(uc, pc, target, sizeof(target)));
    OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, unexpected_block, NULL, Alias,
                   Alias));
    OK(uc_emu_start(uc, pc, pc + sizeof(target), 0, 0));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_reg_write(uc, UC_X86_REG_EAX, &value));
    for (unsigned i = 0; i < 32; ++i)
        OK(uc_emu_start(uc, Code, Code + sizeof(writer), 0, 0));
    ptr = Alias + Page + offset - 4;
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_emu_start(uc, Code, Code + sizeof(writer), 0, 0));
    OK(uc_emu_start(uc, pc, pc + sizeof(target), 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
    TEST_CHECK(value == 0x37);
    OK(uc_mem_unmap(uc, Alias, 2 * Page));
    OK(uc_close(uc));
}

static void test_external_alias(void)
{
    for (unsigned split = 0; split < 2; ++split) {
        external_alias(false, 0, split);
        external_alias(false, 1, split);
        external_alias(true, 0, split);
        external_alias(true, 1, split);
    }
    external_alias_boundary(0);
    external_alias_boundary(64);
}

struct remap_read {
    unsigned calls;
    uint32_t perms;
    uint32_t replacement;
};

static void replace_before_read(uc_engine *uc, uc_mem_type type,
                                uint64_t address, int size, int64_t value,
                                void *opaque)
{
    struct remap_read *state = opaque;
    TEST_CHECK(type == UC_MEM_READ && address == Data && size == 4);
    ++state->calls;
    OK(uc_mem_unmap(uc, Data, Page));
    if (state->perms) {
        uint32_t word = LEINT32(state->replacement);
        OK(uc_mem_map(uc, Data, Page, state->perms));
        OK(uc_mem_write(uc, Data, &word, sizeof(word)));
    }
}

static void read_hook_remap(bool warm)
{
    const uint8_t code[] = {0x8b, 0x07}; /* mov eax,[rdi] */
    uint32_t modes[] = {UC_PROT_READ, UC_PROT_WRITE, 0};
    uc_err errors[] = {UC_ERR_OK, UC_ERR_READ_PROT, UC_ERR_READ_UNMAPPED};
    for (unsigned i = 0; i < 3; ++i) {
        uc_engine *uc;
        uc_hook hook;
        struct remap_read state = {0, modes[i], 0x89abcdef};
        uint64_t ptr = Data;
        uint32_t value = 17;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
        if (warm) {
            /* Prime the data translation before adding the read observer.
             * Revalidation must never replay its notification. */
            OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        }
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &value));
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, replace_before_read,
                       &state, Data, Data));
        uc_assert_err(errors[i], uc_emu_start(uc, Code, Code + sizeof(code),
                                              0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
        TEST_CHECK(value == (i == 0 ? state.replacement : 17));
        TEST_CHECK(state.calls == 1);
        OK(uc_close(uc));
    }
}

static void test_read_hook_remap(void)
{
    read_hook_remap(false);
    read_hook_remap(true);
}

struct store_events {
    uint32_t perms;
    unsigned before, after;
};

static void remap_second_store(uc_engine *uc, uc_mem_type type,
                               uint64_t address, int size, int64_t value,
                               void *opaque)
{
    struct store_events *events = opaque;
    uint64_t pc = 0;
    OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
    TEST_CHECK(pc == Code);
    TEST_CHECK(address == Data && size == 4);
    if (type == UC_MEM_WRITE_AFTER) {
        uint32_t actual = 0;
        ++events->after;
        OK(uc_mem_read(uc, Data, &actual, sizeof(actual)));
        TEST_CHECK(LEINT32(actual) == value);
        return;
    }
    TEST_CHECK(type == UC_MEM_WRITE);
    if (++events->before == 2) {
        OK(uc_mem_unmap(uc, Data, Page));
        if (events->perms)
            OK(uc_mem_map(uc, Data, Page, events->perms));
    }
}

static void test_write_hook_remap(void)
{
    const uint8_t code[] = {0x89, 0x07}; /* mov [rdi],eax */
    const uint32_t modes[] = {UC_PROT_WRITE, UC_PROT_READ, 0};
    const uc_err errors[] = {UC_ERR_OK, UC_ERR_WRITE_PROT,
                             UC_ERR_WRITE_UNMAPPED};
    for (unsigned i = 0; i < 3; ++i) {
        uc_engine *uc;
        uc_hook hook;
        struct store_events events = {modes[i], 0, 0};
        uint64_t ptr = Data, pc;
        uint32_t value = 17;
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Page, UC_PROT_READ | UC_PROT_WRITE));
        OK(uc_mem_write(uc, Code, code, sizeof(code)));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
        OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE | UC_HOOK_MEM_WRITE_AFTER,
                       remap_second_store, &events, Data, Data));
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &value));
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        value = 23;
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &value));
        uc_assert_err(errors[i], uc_emu_start(uc, Code, Code + sizeof(code),
                                              0, 0));
        TEST_CHECK(events.before == 2);
        TEST_CHECK(events.after == (i == 0 ? 2 : 1));
        OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
        TEST_CHECK(pc == Code + (i == 0 ? sizeof(code) : 0));
        if (modes[i]) {
            OK(uc_mem_read(uc, Data, &value, sizeof(value)));
            TEST_CHECK(LEINT32(value) == (i == 0 ? 23 : 0));
        }
        OK(uc_close(uc));
    }
}

struct observed_loop {
    uint64_t pc;
    uint32_t left;
};

static void check_access_state(uc_engine *uc, uc_mem_type type,
                               uint64_t address, int size, int64_t value,
                               void *opaque)
{
    struct observed_loop *loop = opaque;
    uint64_t pc = 0;
    uint32_t count = 0, flags = 0;
    OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
    OK(uc_reg_read(uc, UC_X86_REG_ECX, &count));
    OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
    TEST_CHECK(pc == loop->pc);
    TEST_CHECK(loop->left > 0);
    --loop->left;
    TEST_CHECK(count == loop->left);
    TEST_CHECK(!!(flags & 0x40) == (loop->left == 0));
}

static void test_access_state_after_flush(void)
{
    /* dec ecx / mov eax,[rdi] / jnz start / jmp over int3 */
    const uint8_t code[] = {0xff, 0xc9, 0x8b, 0x07, 0x75, 0xfa, 0xeb, 1, 0xcc};
    uc_engine *uc;
    uc_hook hook;
    struct observed_loop loop;
    uint64_t ptr = Data;
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_hook_add(uc, &hook, UC_HOOK_MEM_READ, check_access_state, &loop, 1,
                   0));
    for (unsigned i = 0; i < 8; ++i) {
        /* Reuse the translation buffer for an identical load at a new PC.
         * Each iteration has the same host return address but live flags. */
        uint64_t start = Code + i * 32;
        OK(uc_ctl_flush_tb(uc));
        OK(uc_mem_write(uc, start, code, sizeof(code)));
        loop.pc = start + 2;
        loop.left = 100;
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &loop.left));
        OK(uc_emu_start(uc, start, start + sizeof(code), 0, 0));
        TEST_CHECK(loop.left == 0);
    }
    OK(uc_close(uc));
}

/* Host edits can span adjacent regions, including protected RAM.
 * Require the whole range to be mapped before copying any bytes. */
static void test_host_edit_ranges(void)
{
    const uint8_t store[] = {0x2e, 0x89, 0x07}; /* mov cs:[rdi],eax */
    const uint8_t a[] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint8_t b[] = {9, 8, 7, 6, 5, 4, 3, 2};
    uint8_t storage[Page] = {0};
    uint8_t copy[sizeof(a)] = {0};
    uint64_t start = Data + Page - 4;
    uc_engine *uc;
    uc_context *snapshot;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_READ | UC_PROT_EXEC));
    OK(uc_mem_write(uc, Code, store, sizeof(store)));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
    OK(uc_mem_write(uc, start, a, 4));
    uc_assert_err(UC_ERR_WRITE_UNMAPPED, uc_mem_write(uc, start, b, sizeof(b)));
    uc_assert_err(UC_ERR_READ_UNMAPPED,
                  uc_mem_read(uc, start, copy, sizeof(copy)));
    TEST_CHECK(copy[0] == 0);
    OK(uc_mem_read(uc, start, copy, 4));
    TEST_CHECK(!memcmp(copy, a, 4));

    OK(uc_mem_map_ptr(uc, Data + Page, Page, UC_PROT_NONE, storage));
    OK(uc_mem_write(uc, start, a, sizeof(a)));
    TEST_CHECK(!memcmp(storage, a + 4, 4));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY));
    OK(uc_context_alloc(uc, &snapshot));
    OK(uc_context_save(uc, snapshot));
    OK(uc_mem_write(uc, start, b, sizeof(b)));
    OK(uc_mem_read(uc, start, copy, sizeof(copy)));
    TEST_CHECK(!memcmp(copy, b, sizeof(copy)));
    TEST_CHECK(!memcmp(storage, a + 4, 4));
    OK(uc_context_restore(uc, snapshot));
    OK(uc_mem_read(uc, start, copy, sizeof(copy)));
    TEST_CHECK(!memcmp(copy, a, sizeof(copy)));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &start));
    uc_assert_err(UC_ERR_WRITE_PROT, uc_emu_start(uc, Code, Code + 3, 0, 0));
    OK(uc_context_free(snapshot));
    OK(uc_close(uc));
}

static void write_device(uc_engine *uc, uint64_t offset, unsigned size,
                         uint64_t value, void *opaque)
{
    TEST_CHECK(offset == 0 && size == 1 && value == 0x34);
    ++*(unsigned *)opaque;
}

static void test_snapshot_device_write(void)
{
    const uint8_t bytes[] = {0x12, 0x34};
    const uint64_t start = Data + Page - 1;
    uc_engine *uc;
    uc_context *snapshot;
    unsigned calls = 0;
    uint8_t value;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
    OK(uc_mmio_map(uc, Data + Page, Page, NULL, NULL, write_device, &calls));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY));
    OK(uc_context_alloc(uc, &snapshot));
    OK(uc_context_save(uc, snapshot));
    OK(uc_mem_write(uc, start, bytes, sizeof(bytes)));
    OK(uc_mem_read(uc, start, &value, 1));
    TEST_CHECK(value == bytes[0] && calls == 1);
    OK(uc_context_restore(uc, snapshot));
    OK(uc_mem_read(uc, start, &value, 1));
    TEST_CHECK(value == 0 && calls == 1);
    OK(uc_context_free(snapshot));
    OK(uc_close(uc));
}

/* Removing execute permission lets the guest write without a code
 * trap. Restoring execute must never expose a stale translation. */
static void test_executable_transition(void)
{
    const uint8_t code[] = {0x2e, 0xb8, 1, 0, 0, 0, 0xeb, 1, 0xcc};
    const uint8_t store[] = {0x2e, 0x89, 0x07};
    const unsigned rx = UC_PROT_READ | UC_PROT_EXEC;
    uc_engine *uc;
    uint64_t ptr = Code + 2;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, rx));
    OK(uc_mem_map(uc, Data, Page, rx));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_mem_write(uc, Data, store, sizeof(store)));
    for (uint32_t i = 1; i <= 4; ++i) {
        uint32_t value = 0;
        uint8_t next = i + 1;
        OK(uc_emu_start(uc, Code, Code + sizeof(code), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &value));
        TEST_CHECK(value == i);
        TEST_MSG("edit=%u result=%u", i, value);
        if (i == 4) {
            break;
        }
        value = next;
        if (i == 1) {
            OK(uc_mem_write(uc, ptr, &next, 1));
        } else {
            OK(uc_mem_protect(uc, Code, Page, UC_PROT_READ | UC_PROT_WRITE));
            if (i == 2) {
                OK(uc_mem_write(uc, ptr, &next, 1));
            } else {
                OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
                OK(uc_reg_write(uc, UC_X86_REG_EAX, &value));
                OK(uc_emu_start(uc, Data, Data + sizeof(store), 0, 0));
            }
            OK(uc_mem_protect(uc, Code, Page, rx));
        }
    }
    OK(uc_close(uc));
}

static uint64_t read_device(uc_engine *uc, uint64_t offset, unsigned size,
                            void *opaque)
{
    TEST_CHECK(offset == 4 && size == 4);
    ++*(unsigned *)opaque;
    return 0xabcd;
}

static void check_load(uc_engine *uc, uint64_t ptr, uint32_t expected)
{
    uint32_t result;
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
    OK(uc_emu_start(uc, Code, Code + 3, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &result));
    TEST_CHECK(result == expected);
    TEST_MSG("address=%llx result=%x", (unsigned long long)ptr, result);
}

/* Grow the section table around a live MMIO mapping. Insert pages
 * in the middle, then widen the shared address prefix several times.
 * Check live lookups across insertion, deletion and permission changes. */
static void test_sparse_region_growth(void)
{
    static const uint64_t banks[] = {
        0, 1u << 23, 1u << 30, UINT64_C(1) << 39, UINT64_C(1) << 45,
    };
    enum { PerBank = 23, Count = PerBank * sizeof(banks) / sizeof(banks[0]) };
    const uint8_t load[] = {0x2e, 0x8b, 0x07}; /* mov eax,cs:[rdi] */
    uc_engine *uc;
    uint64_t addresses[Count];
    unsigned reads = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, load, sizeof(load)));
    OK(uc_mmio_map(uc, Data, Page, read_device, &reads, NULL, NULL));
    check_load(uc, Data + 4, 0xabcd);
    for (unsigned i = 0; i < Count; ++i) {
        uint8_t value = i + 1;
        uint64_t addr = banks[i / PerBank] + Alias +
                        (i * 7 % PerBank) * 2 * Page;
        addresses[i] = addr;
        OK(uc_mem_map(uc, addr, Page, UC_PROT_READ));
        OK(uc_mem_write(uc, addr, &value, 1));
        check_load(uc, addr, value);
        if (i == PerBank) {
            OK(uc_mem_unmap(uc, addresses[0], Page));
            OK(uc_mem_map(uc, addresses[0], Page, UC_PROT_READ));
            check_load(uc, addresses[0], 0);
        }
    }
    OK(uc_mem_map(uc, 0x200000, 0x200000, UC_PROT_READ));
    check_load(uc, 0x3ffffc, 0);
    for (unsigned i = 0; i < Count; ++i) {
        uint64_t gap = addresses[i] + Page;
        check_load(uc, addresses[i], i ? i + 1 : 0);
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &gap));
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_emu_start(uc, Code, Code + 3, 0, 0));
    }
    check_load(uc, Data + 4, 0xabcd);
    OK(uc_mem_protect(uc, addresses[1], Page, UC_PROT_NONE));
    OK(uc_reg_write(uc, UC_X86_REG_RDI, &addresses[1]));
    uc_assert_err(UC_ERR_READ_PROT, uc_emu_start(uc, Code, Code + 3, 0, 0));
    OK(uc_mem_map(uc, 0, Page, UC_PROT_READ));
    check_load(uc, 0, 0);
    check_load(uc, Data + 4, 0xabcd);
    TEST_CHECK(reads == 3);
    OK(uc_close(uc));
}

/* Replace a large leaf with individual pages, then reverse the
 * operation. The replacement section can itself be a large leaf or a
 * device. Retiring a section must not leave stale MMIO indices. */
static void test_region_replacement(void)
{
    const uint8_t load[] = {0x2e, 0x8b, 0x07};
    const uint64_t large = 0x200000;
    const uint64_t moved = UINT64_C(1) << 42;
    const uint8_t one = 1;
    uc_engine *uc;
    unsigned reads = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, load, sizeof(load)));
    OK(uc_mem_map(uc, large, large, UC_PROT_READ));
    OK(uc_mem_map(uc, moved, large, UC_PROT_READ));
    OK(uc_mem_write(uc, moved, &one, 1));
    OK(uc_mmio_map(uc, Data, Page, read_device, &reads, NULL, NULL));
    for (unsigned i = 0; i < 48; ++i) {
        uint64_t ptr = large + (1 + i * 7) * Page;
        uint64_t hole = ptr - Page;
        uint8_t byte = i + 1;
        check_load(uc, ptr, 0);
        OK(uc_mem_unmap(uc, large, large));
        OK(uc_mem_map(uc, ptr, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, ptr, &byte, 1));
        check_load(uc, ptr, byte);
        check_load(uc, moved, 1);
        check_load(uc, Data + 4, 0xabcd);
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &hole));
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_emu_start(uc, Code, Code + 3, 0, 0));
        OK(uc_mem_unmap(uc, ptr, Page));
        OK(uc_mem_map(uc, large, large, UC_PROT_READ));
    }
    TEST_CHECK(reads == 48);
    OK(uc_mem_unmap(uc, moved, large));
    check_load(uc, Data + 4, 0xabcd);
    OK(uc_mem_unmap(uc, Data, Page));
    OK(uc_mem_map(uc, Data, Page, UC_PROT_READ));
    check_load(uc, Data + 4, 0);
    TEST_CHECK(reads == 49);
    OK(uc_close(uc));
}

/* An empty memory space and an isolated mapping at zero can each
 * follow a larger dispatch. Neither must retain old translations,
 * device callbacks or a stale pointer to the previous first section. */
static void test_empty_dispatch_reuse(void)
{
    const uint8_t load[] = {0x2e, 0x8b, 0x07};
    const uint8_t bswap[] = {0x2e, 0x0f, 0xc8};
    uc_engine *uc;
    unsigned reads = 0;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t reg = 1 + i;
        OK(uc_mem_map(uc, 0, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, 0, bswap, sizeof(bswap)));
        OK(uc_reg_write(uc, UC_X86_REG_EAX, &reg));
        OK(uc_emu_start(uc, 0, sizeof(bswap), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &reg));
        TEST_CHECK(reg == (1 + i) << 24);

        OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, load, sizeof(load)));
        OK(uc_mem_unmap(uc, 0, Page));
        OK(uc_mmio_map(uc, 0, Page, read_device, &reads, NULL, NULL));
        for (unsigned j = 0; j < i * 3; ++j) {
            OK(uc_mem_map(uc, Data + j * Page, Page, UC_PROT_READ));
            check_load(uc, Data + j * Page, 0);
        }
        check_load(uc, 4, 0xabcd);
        if (i) {
            OK(uc_mem_unmap(uc, Data, i * 3 * Page));
        }
        OK(uc_mem_unmap(uc, Code, Page));
        OK(uc_mem_unmap(uc, 0, Page));
        uc_assert_err(UC_ERR_FETCH_UNMAPPED, uc_emu_start(uc, 0, 3, 0, 0));
    }
    TEST_CHECK(reads == 4);
    OK(uc_close(uc));
}

/* A single aligned range may be dispatched directly. Check its bounds
 * through guest fetches and loads, including an address that differs only
 * in the high bits. Adding and removing a second range must rebuild the
 * dispatch without carrying an old section or TLB entry into the new one. */
static void test_single_range_bounds(void)
{
    const uint64_t start = UINT64_C(0x100004000);
    const uint64_t end = start + 2 * Page;
    const uint64_t low = start & UINT32_MAX;
    const uint64_t outside[] = {start - 4, end, low};
    const uint8_t load[] = {0x2e, 0x8b, 0x07}; /* mov eax,cs:[rdi] */
    const uint8_t value[] = {0x78, 0x56, 0x34, 0x12};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, start, end - start, UC_PROT_ALL));
    OK(uc_mem_write(uc, start, load, sizeof(load)));
    OK(uc_mem_write(uc, end - sizeof(value), value, sizeof(value)));
    for (unsigned pass = 0; pass < 2; ++pass) {
        uint64_t ptr = end - sizeof(value);
        uint32_t result = 0;
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
        OK(uc_emu_start(uc, start, start + sizeof(load), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &result));
        TEST_CHECK(result == 0x12345678);
        for (unsigned i = 0; i < sizeof(outside) / sizeof(outside[0]); ++i) {
            ptr = outside[i];
            OK(uc_reg_write(uc, UC_X86_REG_RDI, &ptr));
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_emu_start(uc, start, start + sizeof(load), 0, 0));
        }
        uc_assert_err(UC_ERR_FETCH_UNMAPPED,
                      uc_emu_start(uc, low, low + sizeof(load), 0, 0));
        OK(uc_mem_map(uc, low, Page, UC_PROT_READ));
        OK(uc_mem_write(uc, low, value + pass, sizeof(value) - pass));
        OK(uc_reg_write(uc, UC_X86_REG_RDI, &low));
        OK(uc_emu_start(uc, start, start + sizeof(load), 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EAX, &result));
        TEST_CHECK(result == (0x12345678u >> (pass * 8)));
        OK(uc_mem_unmap(uc, low, Page));
    }
    OK(uc_close(uc));
}

TEST_LIST = {{"single_range_bounds", test_single_range_bounds},
             {"sparse_region_growth", test_sparse_region_growth},
             {"region_replacement", test_region_replacement},
             {"empty_dispatch_reuse", test_empty_dispatch_reuse},
             {"host_edit_ranges", test_host_edit_ranges},
             {"snapshot_device_write", test_snapshot_device_write},
             {"executable_transition", test_executable_transition},
             {"access_state_after_flush", test_access_state_after_flush},
             {"late_data_provider", test_late_data_provider},
             {"identity_data_permissions", test_identity_data_permissions},
             {"first_translation", test_first_translation},
             {"mixed_ram_offsets", test_mixed_ram_offsets},
             {"tlb_flush_across_code_pages", test_tlb_flush_across_code_pages},
             {"cached_data_hooks", test_cached_data_hooks},
             {"writable_alias", test_writable_alias},
             {"external_alias", test_external_alias},
             {"read_hook_remap", test_read_hook_remap},
             {"write_hook_remap", test_write_hook_remap},
             {NULL, NULL}};
