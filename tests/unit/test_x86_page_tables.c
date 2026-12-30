/* Modified by NeverD contributors, 2026-12-30:
 * x86 memory byte order and selector widths. */
/* The page tables of x86: reserved bits, accessed bits, and instructions that
 * read an operand and write it back. NeverD contributors, 2026-12-28.
 * Licensed under the same terms as the Unicorn unit tests.
 *
 * The tables follow the Intel manual, volume 3, chapter 5, and what an Intel
 * Core i9-13900H does. Each case runs twice: as the first run of its engine,
 * which can interpret instructions, and with an exit address that the code
 * does not reach, which has every instruction translated. */
#include "unicorn_test.h"
#include <string.h>

#define GDT 0x500
#define CODE 0x1000
#define STACK 0x8000
#define TABLES 0x10000 /* the directory with 32-bit paging, else the PML4 */
#define LAST 0x13000   /* the last table: of the pages from WINDOW on */
#define DATA 0x18000   /* what these pages show */
#define SIZE 0x20000
#define WINDOW 0x400000  /* the pages under test, both at 4 and at 2 MiB */
#define OTHER 0x80000000 /* the page of 4 MiB, 2 MiB or 1 GiB under test */

#define CODE0 0x08
#define DATA0 0x10
#define READ_ONLY 0x18

#define P 1
#define W 2
#define U 4
#define A 0x20
#define D 0x40
#define PS 0x80

typedef struct {
    int number; /* the exception or -1 */
    uint32_t address, cr2;
    int reads; /* told to the hook */
} Result;

static void write32(uc_engine *uc, uint64_t address, uint32_t value)
{
    value = LEINT32(value);
    OK(uc_mem_write(uc, address, &value, sizeof(value)));
}

static uint32_t read32(uc_engine *uc, uint64_t address)
{
    uint32_t value;

    OK(uc_mem_read(uc, address, &value, sizeof(value)));
    return LEINT32(value);
}

static void write_selector(uc_engine *uc, int id, uint16_t value)
{
    OK(uc_reg_write(uc, id, &value));
}

static void write_register(uc_engine *uc, int id, uint32_t value)
{
    OK(uc_reg_write(uc, id, &value));
}

static uint32_t read_register(uc_engine *uc, int id)
{
    uint32_t value = 0;

    OK(uc_reg_read(uc, id, &value));
    return value;
}

static void put_descriptor(uc_engine *uc, int selector, uint8_t access)
{
    const uint8_t d[8] = {0xff, 0xff, 0, 0, 0, access, 0xcf, 0};

    OK(uc_mem_write(uc, GDT + selector, d, sizeof(d)));
}

/* 32-bit code at level 0 with CR0.WP. The first 128 KiB are at their own
 * addresses, WINDOW shows nothing yet. */
static uc_engine *setup(uc_cpu_x86 model, bool pae)
{
    static const int data[] = {UC_X86_REG_SS, UC_X86_REG_DS, UC_X86_REG_ES};
    uint8_t halts[0x1000];
    uc_x86_mmr table;
    uc_engine *uc;
    uint32_t i;

    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, 0, SIZE, UC_PROT_ALL));
    memset(halts, 0xf4, sizeof(halts));
    OK(uc_mem_write(uc, CODE, halts, sizeof(halts)));
    put_descriptor(uc, CODE0, 0x9b);
    put_descriptor(uc, DATA0, 0x93);
    put_descriptor(uc, READ_ONLY, 0x91);
    memset(&table, 0, sizeof(table));
    table.base = GDT;
    table.limit = 0x1f;
    OK(uc_reg_write(uc, UC_X86_REG_GDTR, &table));
    write_selector(uc, UC_X86_REG_CS, CODE0);
    for (i = 0; i < 3; i++) {
        write_selector(uc, data[i], DATA0);
    }
    write_register(uc, UC_X86_REG_ESP, STACK);

    if (pae) {
        /* the entries of 1 GiB, 2 MiB and 4 KiB have 8 bytes */
        write32(uc, TABLES, 0x11000 | P);
        write32(uc, TABLES + 16, 0x14000 | P);
        write32(uc, 0x11000, 0x12000 | P | W | U);
        write32(uc, 0x11010, LAST | P | W | U);
        for (i = 0; i < SIZE; i += 0x1000) {
            write32(uc, 0x12000 + (i >> 9), i | P | W | U);
        }
        write_register(uc, UC_X86_REG_CR4, 0x20);
    } else {
        write32(uc, TABLES, 0x12000 | P | W | U);
        write32(uc, TABLES + 4, LAST | P | W | U);
        for (i = 0; i < SIZE; i += 0x1000) {
            write32(uc, 0x12000 + (i >> 10), i | P | W | U);
        }
        write_register(uc, UC_X86_REG_CR4, 0x10);
    }
    write_register(uc, UC_X86_REG_CR3, TABLES);
    write_register(uc, UC_X86_REG_CR0, 0x80010031);
    return uc;
}

static void on_interrupt(uc_engine *uc, uint32_t number, void *data)
{
    ((Result *)data)->number = (int)number;
    OK(uc_emu_stop(uc));
}

static void on_read(uc_engine *uc, uc_mem_type type, uint64_t address, int size,
                    int64_t value, void *data)
{
    ((Result *)data)->reads++;
}

static Result run(uc_engine *uc, const uint8_t *code, size_t length,
                  bool translated, bool hooked)
{
    uint64_t exits = 0x7ffffff0;
    Result result = {-1, 0, 0, 0};
    uc_hook hook, reads;

    OK(uc_mem_write(uc, CODE, code, length));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &result, 1, 0));
    if (hooked) {
        /* memory hooks are told physical addresses */
        OK(uc_hook_add(uc, &reads, UC_HOOK_MEM_READ, on_read, &result,
                       (uint64_t)DATA, (uint64_t)DATA + 0x1fff));
    }
    if (translated) {
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, &exits, 1));
    }
    OK(uc_emu_start(uc, CODE, exits, 0, 0));
    OK(uc_hook_del(uc, hook));
    if (hooked) {
        OK(uc_hook_del(uc, reads));
    }
    result.address = read_register(uc, UC_X86_REG_EIP) - CODE;
    result.cr2 = read_register(uc, UC_X86_REG_CR2);
    return result;
}

#define COUNT(a) (sizeof(a) / sizeof(*(a)))

/* ---- reserved bits ---- */

static void test_x86_reserved_bits_of_page_tables(void)
{
    static const struct {
        const char *name;
        uc_cpu_x86 model;
        bool pae;
        uint32_t low, high; /* the entry of the page at OTHER */
        bool refused;
    } cases[] = {
        /* A page of 4 MiB, with 40 bits of a physical address, has bits 39:32
         * in bits 20:13 of its entry. */
        {"4 MiB", UC_CPU_X86_QEMU64, false, P | W | PS, 0, false},
        {"4 MiB, PAT", UC_CPU_X86_QEMU64, false, P | W | PS | 0x1000, 0, false},
        {"4 MiB at 32 GiB", UC_CPU_X86_QEMU64, false, P | W | PS | 0x10000, 0,
         false},
        {"4 MiB, bit 21", UC_CPU_X86_QEMU64, false, P | W | PS | 0x200000, 0,
         true},
        /* with 36 bits */
        {"4 MiB, 36 bits", UC_CPU_X86_PENTIUM3, false, P | W | PS | 0x10000, 0,
         false},
        {"4 MiB, 36 bits, bit 17", UC_CPU_X86_PENTIUM3, false,
         P | W | PS | 0x20000, 0, true},
        {"4 MiB, 36 bits, bit 20", UC_CPU_X86_PENTIUM3, false,
         P | W | PS | 0x100000, 0, true},
        /* without PSE-36 */
        {"4 MiB, 32 bits", UC_CPU_X86_PENTIUM, false, P | W | PS, 0, false},
        {"4 MiB, 32 bits, bit 13", UC_CPU_X86_PENTIUM, false,
         P | W | PS | 0x2000, 0, true},
        {"4 MiB, 32 bits, bit 16", UC_CPU_X86_PENTIUM, false,
         P | W | PS | 0x10000, 0, true},
        /* PAE paging */
        {"2 MiB", UC_CPU_X86_QEMU64, true, P | W | PS, 0, false},
        {"2 MiB, bit 13", UC_CPU_X86_QEMU64, true, P | W | PS | 0x2000, 0,
         true},
        {"2 MiB, bit 40", UC_CPU_X86_QEMU64, true, P | W | PS, 0x100, true},
        {"2 MiB, 36 bits", UC_CPU_X86_PENTIUM3, true, P | W | PS, 8, false},
        {"2 MiB, 36 bits, bit 36", UC_CPU_X86_PENTIUM3, true, P | W | PS, 0x10,
         true},
        {"2 MiB, 36 bits, bit 39", UC_CPU_X86_PENTIUM3, true, P | W | PS, 0x80,
         true},
        /* PAE without PSE-36, and no CPUID leaf 80000008H: 36 bits */
        {"2 MiB, no width", UC_CPU_X86_QEMU32, true, P | W | PS, 8, false},
        {"2 MiB, no width, bit 36", UC_CPU_X86_QEMU32, true, P | W | PS, 0x10,
         true},
        /* the leaf states 32 bits */
        {"2 MiB, 32 bits", UC_CPU_X86_COREDUO, true, P | W | PS, 0, false},
        {"2 MiB, 32 bits, bit 32", UC_CPU_X86_COREDUO, true, P | W | PS, 1,
         true},
    };
    /* mov eax, [OTHER + 0x7000]; hlt */
    static const uint8_t load[] = {0xa1, 0x00, 0x70, 0x00, 0x80, 0xf4};
    size_t i;
    int translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(cases[i].model, cases[i].pae);
            const uint32_t entry =
                cases[i].pae ? 0x14000 : TABLES + (OTHER >> 20);
            uint32_t after, eax;
            Result r;

            /* the same number at 32 GiB */
            OK(uc_mem_map(uc, 0x800000000, SIZE, UC_PROT_ALL));
            write32(uc, 0x7000, 0x600df00d);
            write32(uc, 0x800007000, 0x600df00d);
            write32(uc, entry, cases[i].low);
            if (cases[i].pae) {
                write32(uc, entry + 4, cases[i].high);
            }
            r = run(uc, load, sizeof(load), translated != 0, false);
            after = read32(uc, entry);
            eax = read_register(uc, UC_X86_REG_EAX);
            TEST_CHECK(
                cases[i].refused
                    ? r.number == 14 && r.cr2 == OTHER + 0x7000 && !(after & A)
                    : r.number == -1 && (after & A) && eax == 0x600df00d);
            TEST_MSG("%s (%s): exception %d, CR2 is %x, the entry %x, eax %x",
                     cases[i].name, translated ? "translated" : "first run",
                     r.number, r.cr2, after, eax);
            OK(uc_close(uc));
        }
    }
}

/* ---- accessed bits of a page of 1 GiB ---- */

/* The entry of a page gets its accessed bit with an access that is made, also
 * when the page has 1 GiB. */
static void test_x86_accessed_bit_of_1g_page(void)
{
    static const struct {
        uint32_t entry; /* of the page at 1 GiB */
        bool refused;
    } cases[] = {
        {P | W | PS, false},
        {P | PS, true},              /* not writable */
        {P | W | PS | 0x2000, true}, /* a reserved bit */
    };
    static const uint8_t code[] = {
        0xb8, 0x00, 0x00, 0x01, 0x00, /* mov eax, TABLES */
        0x0f, 0x22, 0xd8,             /* mov cr3, rax */
        0xb8, 0x33, 0x00, 0x01, 0x80, /* mov eax, PG | WP | NE | MP | PE */
        0x0f, 0x22, 0xc0,             /* mov cr0, rax */
        0xb8, 0x00, 0x70, 0x00, 0x40, /* mov eax, 0x40007000 */
        0x89, 0x00,                   /* mov [rax], eax */
        0xf4,
    };
    size_t i;
    int translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (translated = 0; translated < 2; translated++) {
            uint64_t exits = 0x7ffffff0, rsp = STACK, cr0 = 0, cr3 = TABLES;
            uint64_t cr4 = 0x20;
            Result r = {-1, 0, 0, 0};
            uint8_t halts[0x1000];
            uc_hook hook;
            uc_engine *uc;
            uint32_t entry;

            memset(halts, 0xf4, sizeof(halts));
            OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
            OK(uc_mem_map(uc, 0, SIZE, UC_PROT_ALL));
            OK(uc_mem_write(uc, CODE, halts, sizeof(halts)));
            OK(uc_mem_write(uc, CODE, code, sizeof(code)));
            write32(uc, TABLES, 0x11000 | P | W);
            write32(uc, 0x11000, P | W | PS);
            write32(uc, 0x11008, cases[i].entry);
            /* The engine starts in 64-bit mode without paging: the API turns
             * it on. */
            OK(uc_reg_write(uc, UC_X86_REG_CR4, &cr4));
            OK(uc_reg_write(uc, UC_X86_REG_CR3, &cr3));
            OK(uc_reg_read(uc, UC_X86_REG_CR0, &cr0));
            cr0 |= 0x80010000;
            OK(uc_reg_write(uc, UC_X86_REG_CR0, &cr0));
            OK(uc_reg_write(uc, UC_X86_REG_RSP, &rsp));
            OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &r, 1, 0));
            if (translated) {
                OK(uc_ctl_exits_enable(uc));
                OK(uc_ctl_set_exits(uc, &exits, 1));
            }
            OK(uc_emu_start(uc, CODE, exits, 0, 0));
            entry = read32(uc, 0x11008);
            TEST_CHECK(r.number == (cases[i].refused ? 14 : -1) &&
                       entry ==
                           (cases[i].entry | (cases[i].refused ? 0 : A | D)));
            TEST_MSG("%x (%s): exception %d, the entry is %x", cases[i].entry,
                     translated ? "translated" : "first run", r.number, entry);
            OK(uc_close(uc));
        }
    }
}

/* ---- CR3 outside long mode ---- */

/* CR3 has 64 bits there, too, once 64-bit code has written it. Paging of
 * 32-bit code uses the lower half. */
static void test_x86_cr3_upper_half_and_32bit_paging(void)
{
    static const uint8_t code[] = {
        /* 64-bit code: tables above 4 GiB */
        0x48, 0xb8, 0,    0,    1,    0,    1,
        0,    0,    0,                            /* mov rax, 0x100010000 */
        0x0f, 0x22, 0xd8,                         /* mov cr3, rax */
        0x6a, 0x08, 0x68, 0x40, 0x10, 0x00, 0x00, /* push 8; push 0x1040 */
        0x48, 0xcb,                               /* retfq */
    };
    static const uint8_t code32[] = {
        0x0f, 0x20, 0xc0, 0x0f, 0xba, 0xf0, 0x1f, 0x0f, 0x22, 0xc0, /* no PG */
        0xb9, 0x80, 0x00, 0x00, 0xc0, 0x31, 0xc0, 0x31, 0xd2, 0x0f,
        0x30,                                           /* no EFER.LME */
        0xb8, 0x10, 0x00, 0x00, 0x00, 0x0f, 0x22, 0xe0, /* PSE, no PAE */
        0x0f, 0x20, 0xc0, 0x0f, 0xba, 0xe8, 0x1f, 0x0f, 0x22, 0xc0, /* PG */
        0xa1, 0x00, 0x70, 0x40, 0x00, /* mov eax, [0x407000] */
        0xf4,
    };
    int translated;

    for (translated = 0; translated < 2; translated++) {
        uint64_t exits = 0x7ffffff0, rsp = STACK, cr0 = 0, rax = 0;
        uint64_t cr3 = TABLES, cr4 = 0x20;
        Result r = {-1, 0, 0, 0};
        uint8_t halts[0x1000];
        uc_x86_mmr table;
        uc_hook hook;
        uc_engine *uc;

        memset(halts, 0xf4, sizeof(halts));
        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, 0, SIZE, UC_PROT_ALL));
        OK(uc_mem_map(uc, 0x100000000, SIZE, UC_PROT_ALL));
        OK(uc_mem_write(uc, CODE, halts, sizeof(halts)));
        OK(uc_mem_write(uc, CODE, code, sizeof(code)));
        OK(uc_mem_write(uc, 0x1040, code32, sizeof(code32)));
        put_descriptor(uc, CODE0, 0x9b);
        put_descriptor(uc, DATA0, 0x93);
        memset(&table, 0, sizeof(table));
        table.base = GDT;
        table.limit = 0x1f;
        OK(uc_reg_write(uc, UC_X86_REG_GDTR, &table));
        write32(uc, 0x7000, 0x600df00d);
        /* 4-level tables, with their first page above 4 GiB as well */
        write32(uc, TABLES, 0x11000 | P | W);
        write32(uc, 0x100000000 + TABLES, 0x11000 | P | W);
        write32(uc, 0x11000, P | W | PS);
        /* What 32-bit paging finds there: the first page of 4 MiB twice. The
         * entry at TABLES has a new meaning, but it is in use until PG is
         * off, so the program runs from the tables at 0x100010000 by then. */
        OK(uc_reg_write(uc, UC_X86_REG_CR4, &cr4));
        OK(uc_reg_write(uc, UC_X86_REG_CR3, &cr3));
        OK(uc_reg_read(uc, UC_X86_REG_CR0, &cr0));
        cr0 |= 0x80000000;
        OK(uc_reg_write(uc, UC_X86_REG_CR0, &cr0));
        OK(uc_reg_write(uc, UC_X86_REG_RSP, &rsp));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &r, 1, 0));
        if (translated) {
            OK(uc_ctl_exits_enable(uc));
            OK(uc_ctl_set_exits(uc, &exits, 1));
        }
        OK(uc_emu_start(uc, CODE, 0x1040, 0, 1));
        OK(uc_emu_start(uc, CODE + 10, 0x1040, 0, 1));
        write32(uc, TABLES, P | W | PS);
        write32(uc, TABLES + 4, P | W | PS);
        OK(uc_emu_start(uc, CODE + 13, exits, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
        OK(uc_reg_read(uc, UC_X86_REG_CR3, &cr3));
        TEST_CHECK(r.number == -1 && rax == 0x600df00d && cr3 == 0x100010000);
        TEST_MSG("%s: exception %d, rax is %llx, CR3 %llx",
                 translated ? "translated" : "first run", r.number,
                 (unsigned long long)rax, (unsigned long long)cr3);
        OK(uc_close(uc));
    }
}

/* ---- read, change, write ---- */

typedef struct {
    const char *name;
    uint8_t code[5]; /* the operand is at EDI */
    uint8_t length, size;
} Insn;

static const Insn insns[] = {
    {"add", {0x01, 0x07}, 2, 4},
    {"adc", {0x11, 0x07}, 2, 4},
    {"sub", {0x29, 0x07}, 2, 4},
    {"lock add", {0xf0, 0x01, 0x07}, 3, 4},
    {"or word", {0x66, 0x09, 0x07}, 3, 2},
    {"xor imm", {0x83, 0x37, 0x55}, 3, 4},
    {"inc", {0xff, 0x07}, 2, 4},
    {"lock dec", {0xf0, 0xff, 0x0f}, 3, 4},
    {"not", {0xf7, 0x17}, 2, 4},
    {"lock not", {0xf0, 0xf7, 0x17}, 3, 4},
    {"neg", {0xf7, 0x1f}, 2, 4},
    {"lock neg", {0xf0, 0xf7, 0x1f}, 3, 4},
    {"shl", {0xd1, 0x27}, 2, 4},
    {"sar cl", {0xd3, 0x3f}, 2, 4},
    {"rol", {0xc1, 0x07, 3}, 3, 4},
    {"ror cl", {0xd3, 0x0f}, 2, 4},
    {"rcl", {0xd1, 0x17}, 2, 4},
    {"shld", {0x0f, 0xa4, 0x0f, 3}, 4, 4},
    {"shrd cl", {0x0f, 0xad, 0x0f}, 3, 4},
    {"bts", {0x0f, 0xba, 0x2f, 1}, 4, 4},
    {"btr r", {0x0f, 0xb3, 0x07}, 3, 4},
    {"lock btc", {0xf0, 0x0f, 0xba, 0x3f, 5}, 5, 4},
    {"xadd", {0x0f, 0xc1, 0x07}, 3, 4},
    {"lock xadd", {0xf0, 0x0f, 0xc1, 0x07}, 4, 4},
    {"xchg", {0x87, 0x07}, 2, 4},
    {"cmpxchg", {0x0f, 0xb1, 0x0f}, 3, 4},
    {"lock cmpxchg", {0xf0, 0x0f, 0xb1, 0x0f}, 4, 4},
    {"cmpxchg8b", {0x0f, 0xc7, 0x0f}, 3, 8},
    {"lock cmpxchg8b", {0xf0, 0x0f, 0xc7, 0x0f}, 4, 8},
};

static const Insn reading[] = {
    {"mov", {0x8b, 0x07}, 2, 4},  {"cmp", {0x39, 0x07}, 2, 4},
    {"test", {0x85, 0x07}, 2, 4}, {"bt", {0x0f, 0xba, 0x27, 1}, 4, 4},
    {"mul", {0xf7, 0x27}, 2, 4},
};

/* the operand of an instruction in the two pages at WINDOW */
static Result run_insn(uc_engine *uc, const Insn *insn, uint32_t address,
                       uint32_t entry1, uint32_t entry2, bool translated,
                       bool hooked)
{
    static const uint8_t halt = 0xf4;
    uint8_t code[6];

    write32(uc, LAST, entry1 ? DATA | entry1 : 0);
    write32(uc, LAST + 4, entry2 ? (DATA + 0x1000) | entry2 : 0);
    write_register(uc, UC_X86_REG_EDI, address);
    write_register(uc, UC_X86_REG_EAX, 0);
    write_register(uc, UC_X86_REG_ECX, 1);
    memcpy(code, insn->code, insn->length);
    memcpy(code + insn->length, &halt, 1);
    return run(uc, code, insn->length + 1u, translated, hooked);
}

/* The processor looks the operand up for the store at once, one page after the
 * other. */
static void test_x86_read_modify_write_across_pages(void)
{
    size_t i;
    int translated;

    for (i = 0; i < COUNT(insns); i++) {
        const uint32_t address = WINDOW + 0x1000 - insns[i].size / 2;

        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(UC_CPU_X86_QEMU64, false);
            uint32_t entry;
            Result r;

            /* A second page that is not there: the first is marked as
             * written all the same. */
            r = run_insn(uc, &insns[i], address, P | W, 0, translated != 0,
                         false);
            entry = read32(uc, LAST);
            TEST_CHECK(r.number == 14 && r.address == 0 &&
                       r.cr2 == WINDOW + 0x1000 &&
                       entry == (DATA | P | W | A | D));
            TEST_MSG("%s (%s): exception %d, CR2 is %x, the entry %x",
                     insns[i].name, translated ? "translated" : "first run",
                     r.number, r.cr2, entry);
            OK(uc_close(uc));

            /* With a first page that may not be written it does not come to
             * the second. */
            uc = setup(UC_CPU_X86_QEMU64, false);
            r = run_insn(uc, &insns[i], address, P, 0, translated != 0, false);
            entry = read32(uc, LAST);
            TEST_CHECK(r.number == 14 && r.cr2 == address &&
                       entry == (DATA | P));
            TEST_MSG("%s (%s): exception %d, CR2 is %x, the entry %x",
                     insns[i].name, translated ? "translated" : "first run",
                     r.number, r.cr2, entry);
            OK(uc_close(uc));
        }
    }
    for (i = 0; i < COUNT(reading); i++) {
        const uint32_t address = WINDOW + 0x1000 - reading[i].size / 2;

        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(UC_CPU_X86_QEMU64, false);
            const Result r = run_insn(uc, &reading[i], address, P, P,
                                      translated != 0, false);
            const uint32_t entry1 = read32(uc, LAST);
            const uint32_t entry2 = read32(uc, LAST + 4);

            TEST_CHECK(r.number == -1 && entry1 == (DATA | P | A) &&
                       entry2 == ((DATA + 0x1000) | P | A));
            TEST_MSG("%s (%s): exception %d, the entries are %x and %x",
                     reading[i].name, translated ? "translated" : "first run",
                     r.number, entry1, entry2);
            OK(uc_close(uc));
        }
    }
}

/* Nothing is read, and no hook is told of a read, when the store is refused;
 * the page may be in use for reading. */
static void test_x86_read_modify_write_of_read_only_page(void)
{
    static const uint8_t load[] = {0xa1, 0x40, 0x00, 0x40, 0x00, 0xf4};
    size_t i;
    int translated;

    for (i = 0; i < COUNT(insns); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(UC_CPU_X86_QEMU64, false);
            Result r;

            write32(uc, LAST, DATA | P);
            r = run(uc, load, sizeof(load), translated != 0, true);
            TEST_CHECK(r.number == -1 && r.reads == 1);
            r = run_insn(uc, &insns[i], WINDOW + 0x40, P | A, 0,
                         translated != 0, true);
            TEST_CHECK(r.number == 14 && r.cr2 == WINDOW + 0x40 &&
                       r.reads == 0);
            TEST_MSG("%s (%s): exception %d, CR2 is %x, %d reads",
                     insns[i].name, translated ? "translated" : "first run",
                     r.number, r.cr2, r.reads);
            OK(uc_close(uc));
        }
    }
}

/* A segment that is not writable is refused before the page is looked at. */
static void test_x86_read_modify_write_of_read_only_segment(void)
{
    size_t i;
    int translated;

    for (i = 0; i < COUNT(insns); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(UC_CPU_X86_QEMU64, false);
            Result r;

            write_selector(uc, UC_X86_REG_DS, READ_ONLY);
            r = run_insn(uc, &insns[i], WINDOW, 0, 0, translated != 0, true);
            TEST_CHECK(r.number == 13 && r.address == 0 && r.cr2 == 0);
            TEST_MSG("%s (%s): exception %d, CR2 is %x", insns[i].name,
                     translated ? "translated" : "first run", r.number, r.cr2);
            OK(uc_close(uc));
        }
    }
    for (i = 0; i < COUNT(reading); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(UC_CPU_X86_QEMU64, false);
            Result r;

            write_selector(uc, UC_X86_REG_DS, READ_ONLY);
            r = run_insn(uc, &reading[i], WINDOW, P, 0, translated != 0, true);
            TEST_CHECK(r.number == -1 && r.reads == 1);
            TEST_MSG("%s (%s): exception %d, %d reads", reading[i].name,
                     translated ? "translated" : "first run", r.number,
                     r.reads);
            OK(uc_close(uc));
        }
    }
}

typedef struct {
    int faults;
    uint32_t number;
} Handler;

/* Shows the next page at WINDOW, writable, and goes on behind the store. */
static void on_store_fault(uc_engine *uc, uint32_t number, void *data)
{
    Handler *h = data;

    h->number = number;
    if (h->faults++) {
        OK(uc_emu_stop(uc));
        return;
    }
    write32(uc, LAST, (DATA + 0x1000) | P | W | U);
    write_register(uc, UC_X86_REG_EIP, read_register(uc, UC_X86_REG_EIP) + 2);
}

/* A page fault takes away what the processor knew of its page. So a handler
 * that shows another page there needs no INVLPG, neither for loads nor for
 * code, and whether the instruction is executed again or not. */
static void test_x86_page_fault_forgets_the_page(void)
{
    /* what uses WINDOW; mov esi, eax; mov [ebx], ecx; the same again; hlt */
    static const char *const code[] = {
        "\x8b\x03\x89\xc6\x89\x0b\x8b\x03\xf4",  /* mov eax, [ebx] */
        "\xff\xd3\x89\xc6\x89\x0b\xff\xd3\xf4"}; /* call ebx */
    /* mov eax, VALUE; ret, or data */
    static const uint8_t page[] = {0xb8, 0, 0x55, 0, 0, 0xc3};
    unsigned kind, translated, pae, i;

    for (i = 0; i < 8; i++) {
        uint32_t first, second, expected[2];
        uint64_t exit = SIZE - 1;
        Handler h = {0, 0};
        uc_engine *uc;
        uc_hook hook;

        kind = i & 1;
        translated = i >> 1 & 1;
        pae = i >> 2 & 1;
        uc = setup(UC_CPU_X86_QEMU64, pae != 0);
        for (first = 0; first < 2; first++) {
            uint8_t bytes[sizeof(page)];

            memcpy(bytes, page, sizeof(page));
            bytes[1] = 0x11 * (first + 1);
            OK(uc_mem_write(uc, DATA + first * 0x1000, bytes, sizeof(bytes)));
            memcpy(&expected[first], bytes + kind, 4);
            expected[first] = LEINT32(expected[first]);
        }
        write32(uc, LAST, DATA | P);
        OK(uc_mem_write(uc, CODE, code[kind], 9));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, (void *)on_store_fault, &h, 1,
                       0));
        if (translated) {
            OK(uc_ctl_exits_enable(uc));
            OK(uc_ctl_set_exits(uc, &exit, 1));
        }
        write_register(uc, UC_X86_REG_EBX, WINDOW);
        OK(uc_emu_start(uc, CODE, CODE + 8, 0, 0));
        first = read_register(uc, UC_X86_REG_ESI);
        second = read_register(uc, UC_X86_REG_EAX);
        TEST_CHECK(h.faults == 1 && h.number == 14 && first == expected[0] &&
                   second == expected[1]);
        TEST_MSG("%s, %s, %s: %d faults, the last %u; %#x and %#x, expected "
                 "%#x and %#x",
                 kind ? "code" : "loads", translated ? "translated" : "first",
                 pae ? "PAE" : "32-bit paging", h.faults, h.number, first,
                 second, expected[0], expected[1]);
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_x86_reserved_bits_of_page_tables",
     test_x86_reserved_bits_of_page_tables},
    {"test_x86_accessed_bit_of_1g_page", test_x86_accessed_bit_of_1g_page},
    {"test_x86_cr3_upper_half_and_32bit_paging",
     test_x86_cr3_upper_half_and_32bit_paging},
    {"test_x86_read_modify_write_across_pages",
     test_x86_read_modify_write_across_pages},
    {"test_x86_read_modify_write_of_read_only_page",
     test_x86_read_modify_write_of_read_only_page},
    {"test_x86_read_modify_write_of_read_only_segment",
     test_x86_read_modify_write_of_read_only_segment},
    {"test_x86_page_fault_forgets_the_page",
     test_x86_page_fault_forgets_the_page},
    {NULL, NULL},
};
