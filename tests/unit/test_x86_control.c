/* What x86 processors let a program write to the control registers and to the
 * MSRs beside them. NeverD contributors, 2026-12-28. Licensed under the same
 * terms as the Unicorn unit tests.
 *
 * The tables follow the Intel and AMD manuals. Each case runs twice: as the
 * first run of its engine, which can interpret instructions, and with an exit
 * address that the code does not reach, which has every instruction
 * translated. */
#include "unicorn_test.h"
#include <string.h>

#define GDT 0x500
#define TSS 0x600
#define CODE 0x5000  /* where a program starts, at level 0 */
#define INNER 0x6000 /* where code of another mode or level starts */
#define STACK 0x8000
#define PML4 0x10000 /* 4-level tables that map the first GiB to itself */
#define PDPT 0x14000 /* the same for PAE paging */
#define PDPT2 0x14020
#define SIZE 0x20000

#define CODE0 0x08
#define DATA0 0x10
#define CODE0_32 0x18
#define CODE3 0x23
#define DATA3 0x2b
#define TASK 0x30
#define TABLE_SIZE 0x40

#define EFER 0xc0000080U
#define STAR 0xc0000081U
#define LSTAR 0xc0000082U
#define CSTAR 0xc0000083U
#define FS_BASE 0xc0000100U
#define TSC_AUX 0xc0000103U
#define SYSENTER_CS 0x174U
#define SYSENTER_ESP 0x175U
#define SYSENTER_EIP 0x176U
#define PAT 0x277U

/* where a program runs */
enum {
    LONG_MODE,       /* 64-bit code with paging */
    LONG_LEVEL3,     /* the same at level 3 */
    COMPAT,          /* 32-bit code of a 64-bit system */
    NO_PAGING,       /* 64-bit code as Unicorn starts it, without paging */
    PROTECTED,       /* 32-bit code without paging */
    ENTERING,        /* the same with all set for long mode but CR0.PG */
    ENTERING_LEGACY, /* the same without CR4.PAE */
    ENTERING_TSS16,  /* the same with a 16-bit task state segment */
    PAE_PAGING,      /* 32-bit code with PAE paging */
    REAL_MODE,
};

static void put_descriptor(uc_engine *uc, int selector, uint32_t base,
                           uint32_t limit, uint8_t access, uint8_t flags)
{
    uint8_t d[8];

    d[0] = (uint8_t)limit;
    d[1] = (uint8_t)(limit >> 8);
    d[2] = (uint8_t)base;
    d[3] = (uint8_t)(base >> 8);
    d[4] = (uint8_t)(base >> 16);
    d[5] = access;
    d[6] = (uint8_t)(flags << 4 | (limit >> 16 & 15));
    d[7] = (uint8_t)(base >> 24);
    OK(uc_mem_write(uc, GDT + (selector & ~7), d, sizeof(d)));
}

static void put_entry(uc_engine *uc, uint64_t address, uint64_t value)
{
    OK(uc_mem_write(uc, address, &value, sizeof(value)));
}

static void write_register(uc_engine *uc, int id, uint64_t value)
{
    OK(uc_reg_write(uc, id, &value));
}

static uint64_t read_register(uc_engine *uc, int id)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, id, &value));
    return value;
}

/* A register of a program, which an engine for 16-bit or 32-bit code knows by
 * the name of its lower half. */
static uint64_t read_general(uc_engine *uc, int place, int wide, int narrow)
{
    return read_register(uc, place <= NO_PAGING ? wide : narrow);
}

static void write_msr(uc_engine *uc, uint32_t index, uint64_t value)
{
    uc_x86_msr msr;

    msr.rid = index;
    msr.value = value;
    OK(uc_reg_write(uc, UC_X86_REG_MSR, &msr));
}

static uint64_t read_msr(uc_engine *uc, uint32_t index)
{
    uc_x86_msr msr;

    msr.rid = index;
    msr.value = 0;
    OK(uc_reg_read(uc, UC_X86_REG_MSR, &msr));
    return msr.value;
}

static uc_engine *setup(int place, uc_cpu_x86 model)
{
    static const int data[] = {UC_X86_REG_SS, UC_X86_REG_DS, UC_X86_REG_ES};
    const bool long_mode = place <= NO_PAGING;
    const uint8_t code_flags = long_mode ? 0xa : 0xc;
    const int tss = place == ENTERING_TSS16 ? 0x83 : 0x8b;
    uint8_t halts[0x1000];
    uc_x86_mmr table;
    uc_engine *uc;
    int i;

    memset(halts, 0xf4, sizeof(halts));
    OK(uc_open(UC_ARCH_X86,
               long_mode            ? UC_MODE_64
               : place == REAL_MODE ? UC_MODE_16
                                    : UC_MODE_32,
               &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, 0, SIZE, UC_PROT_ALL));
    for (i = 0; i < SIZE / 0x1000; i++) {
        OK(uc_mem_write(uc, i * 0x1000, halts, sizeof(halts)));
    }
    write_register(uc, long_mode ? UC_X86_REG_RSP : UC_X86_REG_ESP, STACK);
    if (place == REAL_MODE) {
        return uc;
    }

    put_descriptor(uc, CODE0, 0, 0xfffff, 0x9b, code_flags);
    put_descriptor(uc, DATA0, 0, 0xfffff, 0x93, 0xc);
    put_descriptor(uc, CODE0_32, 0, 0xfffff, 0x9b, 0xc);
    put_descriptor(uc, CODE3, 0, 0xfffff, 0xfb, code_flags);
    put_descriptor(uc, DATA3, 0, 0xfffff, 0xf3, 0xc);
    put_descriptor(uc, TASK, TSS, 0x67, (uint8_t)tss, 0);
    put_descriptor(uc, TASK + 8, 0, 0, 0, 0);
    memset(&table, 0, sizeof(table));
    table.base = GDT;
    table.limit = TABLE_SIZE - 1;
    OK(uc_reg_write(uc, UC_X86_REG_GDTR, &table));
    table.selector = TASK;
    table.base = TSS;
    table.limit = 0x67;
    table.flags = tss << 8;
    OK(uc_reg_write(uc, UC_X86_REG_TR, &table));
    write_register(uc, UC_X86_REG_CS, CODE0);
    for (i = 0; i < 3; i++) {
        write_register(uc, data[i], DATA0);
    }

    put_entry(uc, PML4, (PML4 + 0x1000) | 7);
    put_entry(uc, PML4 + 0x1000, (PML4 + 0x2000) | 7);
    for (i = 0; i < 4; i++) {
        put_entry(uc, PDPT + 8 * i, i == 0 ? (PML4 + 0x3000) | 1 : 0);
        put_entry(uc, PDPT2 + 8 * i, i == 0 ? (PML4 + 0x3000) | 1 : 0);
    }
    for (i = 0; i < 512; i++) {
        /* for the system alone, but for the first page of 2 MiB */
        const uint64_t entry = (uint64_t)i << 21 | 0xe3;

        put_entry(uc, PML4 + 0x2000 + 8 * i,
                  place == LONG_LEVEL3 ? entry | 4 : entry);
        put_entry(uc, PML4 + 0x3000 + 8 * i, entry);
    }
    switch (place) {
    case LONG_MODE:
    case LONG_LEVEL3:
    case COMPAT:
        write_register(uc, UC_X86_REG_CR4, 0x20);
        write_register(uc, UC_X86_REG_CR3, PML4);
        write_register(uc, UC_X86_REG_CR0, 0x80000031);
        break;
    case ENTERING:
    case ENTERING_LEGACY:
    case ENTERING_TSS16:
        write_msr(uc, EFER, 0x100);
        write_register(uc, UC_X86_REG_CR4, place == ENTERING_LEGACY ? 0 : 0x20);
        write_register(uc, UC_X86_REG_CR3, PML4);
        write_register(uc, UC_X86_REG_CR0, 0x31);
        break;
    case PAE_PAGING:
        write_register(uc, UC_X86_REG_CR4, 0x20);
        write_register(uc, UC_X86_REG_CR3, PDPT);
        write_register(uc, UC_X86_REG_CR0, 0x80000031);
        break;
    case PROTECTED:
        write_register(uc, UC_X86_REG_CR4, 0);
        write_register(uc, UC_X86_REG_CR0, 0x31);
        break;
    }
    return uc;
}

static void on_interrupt(uc_engine *uc, uint32_t number, void *data)
{
    *(int *)data = (int)number;
    OK(uc_emu_stop(uc));
}

/* Runs the code of a place up to its HLT. Returns the exception that it
 * raises, or -1, and the address of the instruction that raised it. */
static int run(uc_engine *uc, int place, bool translated, const uint8_t *code,
               size_t length, uint64_t *address)
{
    /* push CODE0_32; push INNER; retfq */
    static const uint8_t to_compat[] = {0x6a, CODE0_32, 0x68, 0,   0x60,
                                        0,    0,        0x48, 0xcb};
    /* push DATA3; push STACK; push CODE3; push INNER; retfq */
    static const uint8_t to_level3[] = {0x6a, DATA3, 0x68,  0,    0x80, 0,
                                        0,    0x6a,  CODE3, 0x68, 0,    0x60,
                                        0,    0,     0x48,  0xcb};
    uint64_t start = CODE, exits = 0x7ffffff0;
    int number = -1;
    uc_hook hook;
    uc_err err;

    if (place == COMPAT) {
        OK(uc_mem_write(uc, CODE, to_compat, sizeof(to_compat)));
        start = INNER;
    } else if (place == LONG_LEVEL3) {
        OK(uc_mem_write(uc, CODE, to_level3, sizeof(to_level3)));
        start = INNER;
    }
    OK(uc_mem_write(uc, start, code, length));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &number, 1, 0));
    if (translated) {
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, &exits, 1));
    }
    err = uc_emu_start(uc, CODE, exits, 0, 0);
    OK(uc_hook_del(uc, hook));
    if (err == UC_ERR_INSN_INVALID) {
        number = 6;
    } else {
        OK(err);
    }
    *address = read_general(uc, place, UC_X86_REG_RIP, UC_X86_REG_EIP) - start;
    return number;
}

/* ---- one write ---- */

typedef struct {
    const char *name;
    uc_cpu_x86 model;
    int place;
    uint32_t reg; /* 0, 3 or 4 for a control register, or the MSR */
    uint64_t value;
    bool refused; /* with #GP(0) at the instruction */
    uint64_t result;
} Write;

/* The program: the value into (R|E)AX or EDX:EAX, the write, the same register
 * into (R|E)BX or EDX:EAX, HLT. Returns the offset of the write. */
static size_t write_program(const Write *w, uint8_t *code, size_t *length)
{
    const bool wide = w->place == LONG_MODE || w->place == NO_PAGING;
    size_t n = 0, at;

    if (w->reg <= 4) {
        if (wide) {
            code[n++] = 0x48;
        } else if (w->place == REAL_MODE) {
            code[n++] = 0x66;
        }
        code[n++] = 0xb8;
        memcpy(code + n, &w->value, 8);
        n += wide ? 8 : 4;
        at = n;
        code[n++] = 0x0f;
        code[n++] = 0x22;
        code[n++] = (uint8_t)(0xc0 | w->reg << 3);
        code[n++] = 0x0f;
        code[n++] = 0x20;
        code[n++] = (uint8_t)(0xc3 | w->reg << 3);
    } else {
        const uint32_t high = (uint32_t)(w->value >> 32);

        code[n++] = 0xb9;
        memcpy(code + n, &w->reg, 4);
        n += 4;
        code[n++] = 0xb8;
        memcpy(code + n, &w->value, 4);
        n += 4;
        code[n++] = 0xba;
        memcpy(code + n, &high, 4);
        n += 4;
        at = n;
        code[n++] = 0x0f;
        code[n++] = 0x30;
        code[n++] = 0x0f;
        code[n++] = 0x32;
    }
    code[n++] = 0xf4;
    *length = n;
    return at;
}

static uint64_t register_value(uc_engine *uc, uint32_t reg)
{
    return reg <= 4 ? read_register(uc, UC_X86_REG_CR0 + reg)
                    : read_msr(uc, reg);
}

static void check_writes(const Write *writes, size_t count)
{
    size_t i;
    int translated;

    for (i = 0; i < count; i++) {
        const Write *w = &writes[i];

        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(w->place, w->model);
            const uint64_t before = register_value(uc, w->reg);
            uint64_t address, result, after;
            uint8_t code[40];
            size_t length, at = write_program(w, code, &length);
            int number =
                run(uc, w->place, translated != 0, code, length, &address);

            after = register_value(uc, w->reg);
            if (w->refused) {
                TEST_CHECK(number == 13 && address == at && after == before);
            } else {
                result = w->reg <= 4
                             ? read_general(uc, w->place, UC_X86_REG_RBX,
                                            UC_X86_REG_EBX)
                             : read_general(uc, w->place, UC_X86_REG_RDX,
                                            UC_X86_REG_EDX)
                                       << 32 |
                                   read_general(uc, w->place, UC_X86_REG_RAX,
                                                UC_X86_REG_EAX);
                TEST_CHECK(number == -1 && address == length &&
                           result == w->result && after == w->result);
            }
            TEST_MSG("%s (%s): exception %d at +%d, the register went from "
                     "%llx to %llx",
                     w->name, translated ? "translated" : "first run", number,
                     (int)address, (unsigned long long)before,
                     (unsigned long long)after);
            OK(uc_close(uc));
        }
    }
}

#define COUNT(a) (sizeof(a) / sizeof(*(a)))
#define INTEL UC_CPU_X86_RAPTORLAKE       /* 48-bit linear addresses */
#define INTEL57 UC_CPU_X86_ICELAKE_SERVER /* 57-bit linear addresses */
#define AMD UC_CPU_X86_EPYC_ROME

static void test_x86_cr0_values(void)
{
    static const Write writes[] = {
        {"CD", INTEL, LONG_MODE, 0, 0xc0000031, false, 0xc0000031},
        {"CD and NW", INTEL, LONG_MODE, 0, 0xe0000031, false, 0xe0000031},
        {"NW without CD", INTEL, LONG_MODE, 0, 0xa0000031, true, 0},
        {"NW without CD", INTEL, PROTECTED, 0, 0x20000031, true, 0},
        {"PG without PE", INTEL, LONG_MODE, 0, 0x80000030, true, 0},
        {"PG without PE", INTEL, PROTECTED, 0, 0x80000030, true, 0},
        {"no PG in 64-bit code", INTEL, LONG_MODE, 0, 0x31, true, 0},
        {"no PG in 32-bit code", INTEL, COMPAT, 0, 0x31, false, 0x31},
        {"reserved bits", INTEL, LONG_MODE, 0, 0x9ffaffd1, false, 0x80000011},
        {"reserved bits", INTEL, PROTECTED, 0, 0x1ffaffd1, false, 0x11},
        {"no ET", INTEL, LONG_MODE, 0, 0x80000021, false, 0x80000031},
        {"bit 32", INTEL, LONG_MODE, 0, 0x180000031, true, 0},
        {"bit 63", INTEL, LONG_MODE, 0, 0x8000000080000031, true, 0},
        {"WP and AM", INTEL, LONG_MODE, 0, 0x80050033, false, 0x80050033},
        /* into long mode */
        {"PG", INTEL, ENTERING, 0, 0x80000031, false, 0x80000031},
        {"PG", INTEL, ENTERING_LEGACY, 0, 0x80000031, true, 0},
        {"PG", INTEL, ENTERING_TSS16, 0, 0x80000031, true, 0},
        /* without paging PG has nothing to turn on, the others count */
        {"PG", INTEL, NO_PAGING, 0, 0x80050033, false, 0x50033},
        {"no PE", INTEL, NO_PAGING, 0, 0x30, true, 0},
    };

    check_writes(writes, COUNT(writes));
}

static void test_x86_cr3_values(void)
{
    static const Write writes[] = {
        /* The low bits mean little, but they stay. */
        {"low bits", INTEL, LONG_MODE, 3, 0x10fff, false, 0x10fff},
        {"low bits", INTEL, PROTECTED, 3, 0xffffffff, false, 0xffffffff},
        {"bit 40", INTEL, LONG_MODE, 3, 0x10000010000, true, 0},
        {"bit 51", INTEL, LONG_MODE, 3, 0x8000000010000, true, 0},
        {"bit 52", INTEL, LONG_MODE, 3, 0x10000000010000, true, 0},
        {"bit 63", INTEL, LONG_MODE, 3, 0x8000000000010000, true, 0},
        /* Without paging it is a number. */
        {"any", INTEL, NO_PAGING, 3, 0x8000000000010000, false,
         0x8000000000010000},
    };

    check_writes(writes, COUNT(writes));
}

static void test_x86_cr4_values(void)
{
    static const Write writes[] = {
        {"all that there are", INTEL, LONG_MODE, 4, 0x7507fc, false, 0x7507fc},
        {"bit 13", INTEL, LONG_MODE, 4, 0x2020, true, 0},
        {"bit 14", INTEL, LONG_MODE, 4, 0x4020, true, 0},
        {"bit 15", INTEL, LONG_MODE, 4, 0x8020, true, 0},
        {"bit 15", INTEL, COMPAT, 4, 0x8020, true, 0},
        {"bit 15", INTEL, PROTECTED, 4, 0x8000, true, 0},
        {"bit 15", INTEL, REAL_MODE, 4, 0x8000, true, 0},
        {"bit 19", INTEL, LONG_MODE, 4, 0x80020, true, 0},
        {"bit 31", INTEL, LONG_MODE, 4, 0x80000020, true, 0},
        {"bit 32", INTEL, LONG_MODE, 4, 0x100000020, true, 0},
        {"bit 63", INTEL, LONG_MODE, 4, 0x8000000000000020, true, 0},
        /* flags that a processor lacks */
        {"LA57", INTEL, PROTECTED, 4, 0x1000, true, 0},
        {"SMEP", UC_CPU_X86_CORE2DUO, LONG_MODE, 4, 0x100020, true, 0},
        {"SMAP", UC_CPU_X86_CORE2DUO, LONG_MODE, 4, 0x200020, true, 0},
        {"PKE", UC_CPU_X86_CORE2DUO, LONG_MODE, 4, 0x400020, true, 0},
        {"FSGSBASE", UC_CPU_X86_CORE2DUO, LONG_MODE, 4, 0x10020, true, 0},
        {"OSXSAVE", UC_CPU_X86_CORE2DUO, LONG_MODE, 4, 0x40020, true, 0},
        {"OSFXSR", UC_CPU_X86_CORE2DUO, LONG_MODE, 4, 0x620, false, 0x620},
        /* what long mode does not let go or change */
        {"no PAE", INTEL, LONG_MODE, 4, 0, true, 0},
        {"no PAE", INTEL, COMPAT, 4, 0, true, 0},
        {"no PAE", INTEL, ENTERING, 4, 0, false, 0},
        {"LA57", INTEL57, LONG_MODE, 4, 0x1020, true, 0},
        {"LA57", INTEL57, PROTECTED, 4, 0x1000, false, 0x1000},
    };

    check_writes(writes, COUNT(writes));
}

static void test_x86_msr_values(void)
{
    static const Write writes[] = {
        {"EFER.NXE and SCE", INTEL, LONG_MODE, EFER, 0xd01, false, 0xd01},
        {"EFER bit 1", INTEL, LONG_MODE, EFER, 0x502, true, 0},
        {"EFER bit 9", INTEL, LONG_MODE, EFER, 0x700, true, 0},
        {"EFER bit 63", INTEL, LONG_MODE, EFER, 0x8000000000000500, true, 0},
        {"EFER.SVME", INTEL, LONG_MODE, EFER, 0x1500, true, 0},
        {"EFER.SVME", AMD, LONG_MODE, EFER, 0x1500, false, 0x1500},
        {"EFER.FFXSR", INTEL, LONG_MODE, EFER, 0x4500, true, 0},
        {"no EFER.LME", INTEL, LONG_MODE, EFER, 0x400, true, 0},
        {"no EFER.LME", INTEL, COMPAT, EFER, 0x400, true, 0},
        {"no EFER.LMA", INTEL, LONG_MODE, EFER, 0x100, false, 0x500},
        {"no EFER.LMA", AMD, LONG_MODE, EFER, 0x100, true, 0},
        {"EFER.LMA", AMD, PROTECTED, EFER, 0x500, true, 0},
        {"EFER.LMA", INTEL, PROTECTED, EFER, 0x500, false, 0x100},
        {"EFER.LME", INTEL, PAE_PAGING, EFER, 0x100, true, 0},
        {"SYSENTER_CS", INTEL, LONG_MODE, SYSENTER_CS, 0x12345678, false,
         0x12345678},
        {"SYSENTER_ESP", INTEL, LONG_MODE, SYSENTER_ESP, 0x800000000000, true,
         0},
        {"SYSENTER_ESP", INTEL, PROTECTED, SYSENTER_ESP, 0x800000000000, true,
         0},
        {"SYSENTER_ESP", INTEL, LONG_MODE, SYSENTER_ESP, 0xffff800000000000,
         false, 0xffff800000000000},
        {"SYSENTER_EIP", INTEL, LONG_MODE, SYSENTER_EIP, 0x800000000000, true,
         0},
        {"LSTAR", INTEL, LONG_MODE, LSTAR, 0x800000000000, true, 0},
        {"LSTAR", AMD, LONG_MODE, LSTAR, 0x800000000000, true, 0},
        {"LSTAR", INTEL, LONG_MODE, LSTAR, 0x7fffffffffff, false,
         0x7fffffffffff},
        {"CSTAR", AMD, LONG_MODE, CSTAR, 0x800000000000, true, 0},
        /* The processor's widest address counts, not the paging in use. */
        {"LSTAR", INTEL57, LONG_MODE, LSTAR, 0x800000000000, false,
         0x800000000000},
        {"LSTAR", INTEL57, LONG_MODE, LSTAR, 0x100000000000000, true, 0},
        {"FS_BASE", INTEL, LONG_MODE, FS_BASE, 0x800000000000, true, 0},
        {"FS_BASE", INTEL57, LONG_MODE, FS_BASE, 0x800000000000, false,
         0x800000000000},
        {"PAT", INTEL, LONG_MODE, PAT, 0x0105040600070406, false,
         0x0105040600070406},
        {"PAT type 2", INTEL, LONG_MODE, PAT, 0x0007040600070402, true, 0},
        {"PAT type 3", INTEL, LONG_MODE, PAT, 0x0307040600070406, true, 0},
        {"PAT type 8", INTEL, LONG_MODE, PAT, 0x0807040600070406, true, 0},
        {"TSC_AUX", INTEL, LONG_MODE, TSC_AUX, 0x80000005, false, 0x80000005},
        {"TSC_AUX bit 32", INTEL, LONG_MODE, TSC_AUX, 0x100000005, true, 0},
        {"TSC_AUX bit 32", AMD, LONG_MODE, TSC_AUX, 0x100000005, false, 5},
    };

    check_writes(writes, COUNT(writes));
}

/* ---- the four entries that PAE paging loads with CR3 ---- */

static void test_x86_pae_directory_pointers(void)
{
    /* the last entry of a table, and whether a load of the table fails */
    static const struct {
        uint64_t entry;
        bool refused;
    } cases[] = {
        {0x13001, false},
        {0x13e19, false}, /* ignored bits */
        {0x13003, true},
        {0x13005, true},
        {0x13021, true},
        {0x13041, true},
        {0x13081, true},
        {0x13101, true},
        {0x10000013001, true}, /* bit 40 */
        {0x10000000013001, true},
        {0x8000000000013001, true},
        {0xfffffffffffffffe, false}, /* not present */
    };
    /* mov eax, PDPT2; mov cr3, eax; hlt */
    static const uint8_t load[] = {0xb8, 0x20, 0x40, 0x01, 0x00,
                                   0x0f, 0x22, 0xd8, 0xf4};
    size_t i;
    int translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(PAE_PAGING, INTEL);
            const uint64_t cr3 = cases[i].refused ? PDPT : PDPT2;
            uint64_t address, after;
            int number;

            put_entry(uc, PDPT2 + 24, cases[i].entry);
            number = run(uc, PAE_PAGING, translated != 0, load, sizeof(load),
                         &address);
            after = read_register(uc, UC_X86_REG_CR3);
            TEST_CHECK(number == (cases[i].refused ? 13 : -1) && after == cr3);
            TEST_MSG("%llx (%s): exception %d, CR3 is %llx",
                     (unsigned long long)cases[i].entry,
                     translated ? "translated" : "first run", number,
                     (unsigned long long)after);
            OK(uc_close(uc));
        }
    }
}

/* A write to CR0 or CR4 that changes certain flags loads the entries again. */
static void test_x86_pae_directory_pointers_again(void)
{
    static const struct {
        uint8_t reg, bit;
        bool loads;
    } cases[] = {
        {0, 30, true}, {4, 4, true},  {4, 7, true},
        {4, 20, true}, {0, 3, false}, {0, 1, false},
        {4, 2, false}, {4, 9, false}, {4, 21, false},
    };
    size_t i;
    int translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(PAE_PAGING, INTEL);
            /* mov dword [PDPT + 24], 0x13003; mov eax, crN; bts eax, bit;
             * mov crN, eax; hlt */
            uint8_t code[] = {0xc7, 0x05, 0x18, 0x40, 0x01, 0x00, 0x03,
                              0x30, 0x01, 0x00, 0x0f, 0x20, 0xc0, 0x0f,
                              0xba, 0xe8, 0x00, 0x0f, 0x22, 0xc0, 0xf4};
            uint64_t address;
            int number;

            code[12] = code[19] = (uint8_t)(0xc0 | cases[i].reg << 3);
            code[16] = cases[i].bit;
            number = run(uc, PAE_PAGING, translated != 0, code, sizeof(code),
                         &address);
            TEST_CHECK(number == (cases[i].loads ? 13 : -1) &&
                       address == (cases[i].loads ? 17 : sizeof(code)));
            TEST_MSG("CR%d bit %d (%s): exception %d at +%d", cases[i].reg,
                     cases[i].bit, translated ? "translated" : "first run",
                     number, (int)address);
            OK(uc_close(uc));
        }
    }
}

/* ---- the operand, the level and the block ---- */

/* 32-bit code moves EAX, whatever the upper half of RAX holds. */
static void test_x86_control_operand_of_32bit_code(void)
{
    /* mov cr3, eax; mov dr0, eax; mov rbx, dr0 in 32-bit code; hlt */
    static const uint8_t code[] = {0x0f, 0x22, 0xd8, 0x0f, 0x23,
                                   0xc0, 0x0f, 0x21, 0xc3, 0xf4};
    int translated;

    for (translated = 0; translated < 2; translated++) {
        uc_engine *uc = setup(COMPAT, INTEL);
        uint64_t address, cr3, dr0;
        int number;

        write_register(uc, UC_X86_REG_RAX, 0x7600000000 | PML4);
        number = run(uc, COMPAT, translated != 0, code, sizeof(code), &address);
        cr3 = read_register(uc, UC_X86_REG_CR3);
        dr0 = read_register(uc, UC_X86_REG_DR0);
        TEST_CHECK(number == -1 && cr3 == PML4 && dr0 == PML4);
        TEST_MSG("exception %d, CR3 is %llx, DR0 %llx", number,
                 (unsigned long long)cr3, (unsigned long long)dr0);
        OK(uc_close(uc));
    }
}

/* A register that there is not is an invalid opcode at level 3, too, and so is
 * XSETBV while the system has not enabled it. */
static void test_x86_control_faults_at_level3(void)
{
    static const struct {
        const char *name;
        uint8_t code[4];
        int number;
    } cases[] = {
        {"mov rax, cr0", {0x0f, 0x20, 0xc0, 0x90}, 13},
        {"mov rax, cr1", {0x0f, 0x20, 0xc8, 0x90}, 6},
        {"mov cr7, rax", {0x0f, 0x22, 0xf8, 0x90}, 6},
        {"mov rax, cr8", {0x44, 0x0f, 0x20, 0xc0}, 13},
        {"mov rax, cr9", {0x44, 0x0f, 0x20, 0xc8}, 6},
        {"mov rax, dr0", {0x0f, 0x21, 0xc0, 0x90}, 13},
        {"mov rax, dr9", {0x44, 0x0f, 0x21, 0xc8}, 6},
        {"xsetbv", {0x0f, 0x01, 0xd1, 0x90}, 6},
    };
    size_t i;
    int translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(LONG_LEVEL3, INTEL);
            uint64_t address;
            int number = run(uc, LONG_LEVEL3, translated != 0, cases[i].code,
                             sizeof(cases[i].code), &address);

            TEST_CHECK(number == cases[i].number && address == 0);
            TEST_MSG("%s (%s): exception %d at +%d", cases[i].name,
                     translated ? "translated" : "first run", number,
                     (int)address);
            OK(uc_close(uc));
        }
    }
}

/* EFER decides whether the instruction behind WRMSR exists. */
static void test_x86_wrmsr_enables_the_next_instruction(void)
{
    /* mov ecx, EFER; mov eax, 0x1500; mov edx, 0; wrmsr; stgi; hlt */
    static const uint8_t code[] = {0xb9, 0x80, 0x00, 0x00, 0xc0, 0xb8, 0x00,
                                   0x15, 0x00, 0x00, 0xba, 0x00, 0x00, 0x00,
                                   0x00, 0x0f, 0x30, 0x0f, 0x01, 0xdc, 0xf4};
    int translated;

    for (translated = 0; translated < 2; translated++) {
        uc_engine *uc = setup(LONG_MODE, AMD);
        uint64_t address;
        int number =
            run(uc, LONG_MODE, translated != 0, code, sizeof(code), &address);

        TEST_CHECK(number == -1 && address == sizeof(code));
        TEST_MSG("%s: exception %d at +%d",
                 translated ? "translated" : "first run", number, (int)address);
        OK(uc_close(uc));
    }
}

/* Protection keys count from the write of CR4.PKE on, also for a page that has
 * just been used. */
static void test_x86_cr4_pke_and_a_page_in_use(void)
{
    static const uint8_t code[] = {
        0x31, 0xc9,                   /* xor ecx, ecx */
        0x31, 0xd2,                   /* xor edx, edx */
        0xb8, 0x04, 0x00, 0x00, 0x00, /* mov eax, 4 (no access by key 1) */
        0x0f, 0x01, 0xef,             /* wrpkru */
        0xb8, 0x20, 0x00, 0x00, 0x00, /* mov eax, PAE */
        0x0f, 0x22, 0xe0,             /* mov cr4, rax */
        0x8b, 0x1c, 0x25, 0x00, 0x00, 0x20, 0x00, /* mov ebx, [0x200000] */
        0x0d, 0x00, 0x00, 0x40, 0x00,             /* or eax, PKE */
        0x0f, 0x22, 0xe0,                         /* mov cr4, rax */
        0x8b, 0x1c, 0x25, 0x00, 0x00, 0x20, 0x00, /* mov ebx, [0x200000] */
        0xf4,
    };
    int translated;

    for (translated = 0; translated < 2; translated++) {
        uc_engine *uc = setup(LONG_MODE, INTEL);
        uint64_t address;
        int number;

        OK(uc_mem_map(uc, 0x200000, 0x1000, UC_PROT_ALL));
        /* a page of the user with key 1 */
        put_entry(uc, PML4 + 0x2008, 0x200000 | 0xe7 | 1ULL << 59);
        write_register(uc, UC_X86_REG_CR4, 0x400020);
        number =
            run(uc, LONG_MODE, translated != 0, code, sizeof(code), &address);
        TEST_CHECK(number == 14 && address == 35);
        TEST_MSG("%s: exception %d at +%d",
                 translated ? "translated" : "first run", number, (int)address);
        OK(uc_close(uc));
    }
}

/* ---- CR4.UMIP and CR4.PCIDE ---- */

static void test_x86_umip_and_pcid_are_reported(void)
{
    /* mov eax, 1; cpuid; mov esi, ecx; mov eax, 7; xor ecx, ecx; cpuid; hlt */
    static const uint8_t code[] = {0xb8, 0x01, 0x00, 0x00, 0x00, 0x0f, 0xa2,
                                   0x89, 0xce, 0xb8, 0x07, 0x00, 0x00, 0x00,
                                   0x31, 0xc9, 0x0f, 0xa2, 0xf4};
    static const struct {
        uc_cpu_x86 model;
        bool reported;
    } models[] = {
        {INTEL, true},
        {INTEL57, true},
        {UC_CPU_X86_CORE2DUO, false},
    };
    size_t i;

    for (i = 0; i < COUNT(models); i++) {
        uc_engine *uc = setup(LONG_MODE, models[i].model);
        uint64_t address, pcid, umip;

        TEST_CHECK(run(uc, LONG_MODE, false, code, sizeof(code), &address) ==
                   -1);
        pcid = read_register(uc, UC_X86_REG_RSI) >> 17 & 1;
        umip = read_register(uc, UC_X86_REG_RCX) >> 2 & 1;
        TEST_CHECK(pcid == models[i].reported && umip == models[i].reported);
        TEST_MSG("model %d: PCID %d, UMIP %d", (int)models[i].model, (int)pcid,
                 (int)umip);
        OK(uc_close(uc));
    }
}

/* ---- CPUID leaves that only one vendor defines ---- */

typedef struct {
    uint32_t eax, ebx, ecx, edx;
} Leaf;

static Leaf ask_cpuid(uc_engine *uc, int place, bool translated, uint32_t eax,
                      uint32_t ecx)
{
    /* mov eax, EAX; mov ecx, ECX; cpuid; hlt */
    uint8_t code[13] = {0xb8, 0, 0, 0, 0, 0xb9, 0, 0, 0, 0, 0x0f, 0xa2, 0xf4};
    uint64_t address;
    Leaf leaf;

    memcpy(code + 1, &eax, 4);
    memcpy(code + 6, &ecx, 4);
    /* at level 3 the HLT raises #GP */
    TEST_CHECK(run(uc, place, translated, code, sizeof(code), &address) ==
               (place == LONG_LEVEL3 ? 13 : -1));
    leaf.eax =
        (uint32_t)read_general(uc, place, UC_X86_REG_RAX, UC_X86_REG_EAX);
    leaf.ebx =
        (uint32_t)read_general(uc, place, UC_X86_REG_RBX, UC_X86_REG_EBX);
    leaf.ecx =
        (uint32_t)read_general(uc, place, UC_X86_REG_RCX, UC_X86_REG_ECX);
    leaf.edx =
        (uint32_t)read_general(uc, place, UC_X86_REG_RDX, UC_X86_REG_EDX);
    return leaf;
}

static void test_x86_cpuid_leaves_of_one_vendor(void)
{
    /* the bits of the four registers that must have the value */
    static const struct {
        const char *name;
        uc_cpu_x86 model;
        int place;
        uint32_t eax, ecx;
        Leaf mask, value;
    } cases[] = {
#define ALL {~0U, ~0U, ~0U, ~0U}
        {"the largest leaf, Intel", UC_CPU_X86_HASWELL, LONG_MODE, 0x80000000,
         0, ALL, {0x80000008, 0, 0, 0}},
        {"the largest leaf, AMD", UC_CPU_X86_EPYC, LONG_MODE, 0x80000000, 0,
         {0, ~0U, ~0U, ~0U}, {0, 0x68747541, 0x444d4163, 0x69746e65}},
        {"the largest leaf, Hygon", UC_CPU_X86_DHYANA, LONG_MODE, 0x80000000, 0,
         {0, ~0U, ~0U, ~0U}, {0, 0x6f677948, 0x656e6975, 0x6e65476e}},
        /* Bit 31 of EAX is no part of the number on a Pentium III. */
        {"no extended leaves, leaf 0", UC_CPU_X86_PENTIUM3, PROTECTED,
         0x80000000, 0, ALL, {3, 0x756e6547, 0x6c65746e, 0x49656e69}},
        {"no extended leaves, leaf 1", UC_CPU_X86_PENTIUM3, PROTECTED,
         0x80000001, 0, {~0U, 0, 0, 0}, {0x673, 0, 0, 0}},
        /* SYSCALL and the signature */
        {"features in 64-bit code, Intel", UC_CPU_X86_HASWELL, LONG_MODE,
         0x80000001, 0, {~0U, ~0U, 0, 0x20000800}, {0, 0, 0, 0x20000800}},
        {"features at level 3, Intel", UC_CPU_X86_HASWELL, LONG_LEVEL3,
         0x80000001, 0, {~0U, ~0U, 0, 0x20000800}, {0, 0, 0, 0x20000800}},
        {"features in compatibility mode, Intel", UC_CPU_X86_HASWELL, COMPAT,
         0x80000001, 0, {~0U, ~0U, 0, 0x20000800}, {0, 0, 0, 0x20000000}},
        {"features in protected mode, Intel", UC_CPU_X86_HASWELL, PROTECTED,
         0x80000001, 0, {~0U, ~0U, 0, 0x20000800}, {0, 0, 0, 0x20000000}},
        {"features in 64-bit code, AMD", UC_CPU_X86_EPYC, LONG_MODE,
         0x80000001, 0, {~0U, 0, 0, 0x20000800}, {0x800f12, 0, 0, 0x20000800}},
        {"features in protected mode, AMD", UC_CPU_X86_EPYC, PROTECTED,
         0x80000001, 0, {~0U, 0, 0, 0x20000800}, {0x800f12, 0, 0, 0x20000800}},
        /* the caches */
        {"caches in 80000005, Intel", UC_CPU_X86_HASWELL, LONG_MODE,
         0x80000005, 0, ALL, {0, 0, 0, 0}},
        {"caches in 80000005, AMD", UC_CPU_X86_EPYC, LONG_MODE, 0x80000005, 0,
         ALL, {0x01ff01ff, 0x01ff01ff, 0x20080140, 0x40040140}},
        {"caches in 80000006, Intel", UC_CPU_X86_HASWELL, LONG_MODE,
         0x80000006, 0, ALL, {0, 0, 0x10008040, 0}},
        {"caches in 80000006, AMD", UC_CPU_X86_EPYC, LONG_MODE, 0x80000006, 0,
         {0, 0, ~0U, ~0U}, {0, 0, 0x02006140, 0x00408140}},
        {"the third level, AMD", UC_CPU_X86_EPYC, LONG_MODE, 0x8000001d, 3, ALL,
         {0x163, 0x3c0003f, 0x1fff, 0x6}},
        {"leaf 2, Intel", UC_CPU_X86_HASWELL, LONG_MODE, 2, 0, ALL,
         {1, 0, 0x4d, 0x2c30ff}},
        {"leaf 2, without leaf 4", UC_CPU_X86_PENTIUM3, PROTECTED, 2, 0, ALL,
         {1, 0, 0, 0x2c307d}},
        {"leaf 2, AMD", UC_CPU_X86_EPYC, LONG_MODE, 2, 0, ALL, {0, 0, 0, 0}},
        {"leaf 4, the second level, Intel", UC_CPU_X86_HASWELL, LONG_MODE, 4, 2,
         ALL, {0x143, 0x3c0003f, 0xfff, 0x1}},
        {"leaf 4, the third level, Intel", UC_CPU_X86_HASWELL, LONG_MODE, 4, 3,
         ALL, {0x163, 0x3c0003f, 0x3fff, 0x6}},
        {"leaf 4, AMD", UC_CPU_X86_EPYC, LONG_MODE, 4, 0, ALL, {0, 0, 0, 0}},
        {"leaf 4, the second level, AMD", UC_CPU_X86_EPYC, LONG_MODE, 4, 2, ALL,
         {0, 0, 0, 0}},
        {"leaf 4, Hygon", UC_CPU_X86_DHYANA, LONG_MODE, 4, 0, ALL,
         {0, 0, 0, 0}},
        /* the topology: one processor with one thread */
        {"leaf 11, threads", UC_CPU_X86_HASWELL, LONG_MODE, 11, 0, ALL,
         {0, 1, 0x100, 0}},
        {"leaf 11, cores", UC_CPU_X86_HASWELL, LONG_MODE, 11, 1, ALL,
         {0, 1, 0x201, 0}},
        {"leaf 11, no more levels", UC_CPU_X86_HASWELL, LONG_MODE, 11, 2, ALL,
         {0, 0, 2, 0}},
        /* A leaf that does not exist gives the last basic one (here that of
         * XSAVE: components 0 to 2 in 832 bytes) or zeros. */
        {"beyond the basic leaves, Intel", UC_CPU_X86_HASWELL, LONG_MODE,
         0x1000, 0, {~0U, 0, ~0U, ~0U}, {7, 0, 832, 0}},
        {"beyond the extended leaves, Intel", UC_CPU_X86_HASWELL, LONG_MODE,
         0x80000009, 0, {~0U, 0, ~0U, ~0U}, {7, 0, 832, 0}},
        {"beyond the basic leaves, AMD", UC_CPU_X86_EPYC, LONG_MODE, 0x1000, 0,
         ALL, {0, 0, 0, 0}},
        {"beyond the extended leaves, AMD", UC_CPU_X86_EPYC, LONG_MODE,
         0x80000fff, 0, ALL, {0, 0, 0, 0}},
        {"beyond the extended leaves, Hygon", UC_CPU_X86_DHYANA, LONG_MODE,
         0x80000fff, 0, ALL, {0, 0, 0, 0}},
#undef ALL
    };
    size_t i;
    int translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(cases[i].place, cases[i].model);
            const Leaf got = ask_cpuid(uc, cases[i].place, translated != 0,
                                       cases[i].eax, cases[i].ecx);
            const Leaf mask = cases[i].mask, want = cases[i].value;

            TEST_CHECK((got.eax & mask.eax) == want.eax &&
                       (got.ebx & mask.ebx) == want.ebx &&
                       (got.ecx & mask.ecx) == want.ecx &&
                       (got.edx & mask.edx) == want.edx);
            TEST_MSG("%s (%s): %08x %08x %08x %08x", cases[i].name,
                     translated ? "translated" : "first run", got.eax, got.ebx,
                     got.ecx, got.edx);
            OK(uc_close(uc));
        }
    }
}

/* The system can keep the addresses of its tables from programs. */
static void test_x86_umip(void)
{
    static const struct {
        const char *name;
        uint8_t code[4];
        bool kept; /* by CR4.UMIP */
    } cases[] = {
        {"sgdt [rdi]", {0x0f, 0x01, 0x07, 0x90}, true},
        {"sidt [rdi]", {0x0f, 0x01, 0x0f, 0x90}, true},
        {"sldt eax", {0x0f, 0x00, 0xc0, 0x90}, true},
        {"sldt [rdi]", {0x0f, 0x00, 0x07, 0x90}, true},
        {"str eax", {0x0f, 0x00, 0xc8, 0x90}, true},
        {"smsw eax", {0x0f, 0x01, 0xe0, 0x90}, true},
        {"smsw [rdi]", {0x0f, 0x01, 0x27, 0x90}, true},
        {"verr ax", {0x0f, 0x00, 0xe0, 0x90}, false},
    };
    size_t i;
    int place, flag, translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (place = LONG_MODE; place <= LONG_LEVEL3; place++) {
            for (flag = 0; flag < 2; flag++) {
                const bool refused =
                    place == LONG_LEVEL3 && flag && cases[i].kept;
                uint8_t code[5];

                memcpy(code, cases[i].code, 4);
                /* HLT is not for level 3 */
                code[4] = 0xf4;
                for (translated = 0; translated < 2; translated++) {
                    uc_engine *uc = setup(place, INTEL);
                    uint64_t address, want;
                    int number;

                    write_register(uc, UC_X86_REG_CR4, flag ? 0x820 : 0x20);
                    write_register(uc, UC_X86_REG_RDI, 0x7000);
                    number = run(uc, place, translated != 0, code, sizeof(code),
                                 &address);
                    want = refused ? 0 : place == LONG_MODE ? 5 : 4;
                    TEST_CHECK(number == (place == LONG_MODE ? -1 : 13) &&
                               address == want);
                    TEST_MSG("%s at level %d with UMIP %d (%s): exception %d "
                             "at +%d",
                             cases[i].name, place == LONG_MODE ? 0 : 3, flag,
                             translated ? "translated" : "first run", number,
                             (int)address);
                    OK(uc_close(uc));
                }
            }
        }
    }
}

#define PROGRAM(...) {__VA_ARGS__}

static void test_x86_pcide(void)
{
    static const Write writes[] = {
        {"UMIP", INTEL, LONG_MODE, 4, 0x820, false, 0x820},
        {"UMIP", UC_CPU_X86_CORE2DUO, LONG_MODE, 4, 0x820, true, 0},
        {"PCIDE", INTEL, LONG_MODE, 4, 0x20020, false, 0x20020},
        {"PCIDE", INTEL, COMPAT, 4, 0x20020, false, 0x20020},
        {"PCIDE", INTEL, PROTECTED, 4, 0x20000, true, 0},
        {"PCIDE", INTEL, NO_PAGING, 4, 0x20020, false, 0x20020},
        {"PCIDE", UC_CPU_X86_CORE2DUO, LONG_MODE, 4, 0x20020, true, 0},
    };
    static const struct {
        const char *name;
        int place;
        uint32_t cr3, cr4;
        uint8_t code[20];
        uint8_t length;
        int8_t fault; /* the address of what raises #GP(0), or -1 */
        uint32_t cr3_after;
    } cases[] = {
        /* mov rax, 1 << 63 | PML4 | 0x123; mov cr3, rax; hlt */
        {"a load that keeps the TLB", LONG_MODE, PML4, 0x20020,
         PROGRAM(0x48, 0xb8, 0x23, 0x01, 0x01, 0, 0, 0, 0, 0x80, 0x0f, 0x22,
                 0xd8, 0xf4),
         14, -1, PML4 | 0x123},
        /* the same with bit 62 */
        {"bit 62", LONG_MODE, PML4, 0x20020,
         PROGRAM(0x48, 0xb8, 0x23, 0x01, 0x01, 0, 0, 0, 0, 0x40, 0x0f, 0x22,
                 0xd8, 0xf4),
         14, 10, PML4},
        /* mov rax, cr4; bts eax, 17; mov cr4, rax; hlt */
        {"on with a PCID", LONG_MODE, PML4 | 8, 0x20,
         PROGRAM(0x0f, 0x20, 0xe0, 0x0f, 0xba, 0xe8, 0x11, 0x0f, 0x22, 0xe0,
                 0xf4),
         11, 7, PML4 | 8},
        /* mov rax, cr4; btr eax, 17; mov cr4, rax; hlt */
        {"off with a PCID", LONG_MODE, PML4 | 8, 0x20020,
         PROGRAM(0x0f, 0x20, 0xe0, 0x0f, 0xba, 0xf0, 0x11, 0x0f, 0x22, 0xe0,
                 0xf4),
         11, -1, PML4 | 8},
        /* mov eax, cr0; btr eax, 31; mov cr0, eax; hlt */
        {"no paging", COMPAT, PML4, 0x20020,
         PROGRAM(0x0f, 0x20, 0xc0, 0x0f, 0xba, 0xf0, 0x1f, 0x0f, 0x22, 0xc0,
                 0xf4),
         11, 7, PML4},
    };
    size_t i;
    int translated;

    check_writes(writes, COUNT(writes));
    for (i = 0; i < COUNT(cases); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(cases[i].place, INTEL);
            const int fault = cases[i].fault;
            uint64_t address, cr3;
            int number;

            write_register(uc, UC_X86_REG_CR3, cases[i].cr3);
            write_register(uc, UC_X86_REG_CR4, cases[i].cr4);
            number = run(uc, cases[i].place, translated != 0, cases[i].code,
                         cases[i].length, &address);
            cr3 = read_register(uc, UC_X86_REG_CR3);
            TEST_CHECK(number == (fault < 0 ? -1 : 13) &&
                       address ==
                           (uint64_t)(fault < 0 ? cases[i].length : fault) &&
                       cr3 == cases[i].cr3_after);
            TEST_MSG("%s (%s): exception %d at +%d, CR3 is %llx", cases[i].name,
                     translated ? "translated" : "first run", number,
                     (int)address, (unsigned long long)cr3);
            OK(uc_close(uc));
        }
    }
}

static void test_x86_invpcid(void)
{
    static const uint64_t bad = 0x800000000000; /* not canonical */
    const struct {
        uint64_t type, low, high;
        uint32_t cr4, at; /* where the descriptor is */
        int number;
    } cases[] = {
        {0, 0, 0x5000, 0x20, 0x7000, -1},
        {1, 0, bad, 0x20, 0x7000, -1},
        {2, 0xfff, bad, 0x20, 0x7000, -1},
        {3, 0xfff, bad, 0x20, 0x7000, -1},
        {4, 0, 0, 0x20, 0x7000, 13},
        {1ULL << 32, 0, 0, 0x20, 0x7000, 13},
        {0, 0, bad, 0x20, 0x7000, 13},
        {0, 5, 0, 0x20, 0x7000, 13},
        {1, 5, 0, 0x20, 0x7000, 13},
        {0, 5, 0x5000, 0x20020, 0x7000, -1},
        {1, 5, 0, 0x20020, 0x7000, -1},
        {2, 0x1000, 0, 0x20, 0x7000, 13},
        /* a page that is not there, looked at only for a type that is */
        {3, 0, 0, 0x20, 0x40000000, 14},
        {4, 0, 0, 0x20, 0x40000000, 13},
    };
    /* invpcid rax, [rdi]; hlt */
    static const uint8_t code[] = {0x66, 0x0f, 0x38, 0x82, 0x07, 0xf4};
    size_t i;
    int translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(LONG_MODE, INTEL);
            uint64_t address;
            int number;

            write_register(uc, UC_X86_REG_CR4, cases[i].cr4);
            write_register(uc, UC_X86_REG_RAX, cases[i].type);
            write_register(uc, UC_X86_REG_RDI, cases[i].at);
            put_entry(uc, 0x7000, cases[i].low);
            put_entry(uc, 0x7008, cases[i].high);
            number = run(uc, LONG_MODE, translated != 0, code, sizeof(code),
                         &address);
            TEST_CHECK(number == cases[i].number &&
                       address == (number < 0 ? sizeof(code) : 0));
            TEST_MSG("type %llx, descriptor %llx %llx, CR4 %x (%s): "
                     "exception %d at +%d",
                     (unsigned long long)cases[i].type,
                     (unsigned long long)cases[i].low,
                     (unsigned long long)cases[i].high, cases[i].cr4,
                     translated ? "translated" : "first run", number,
                     (int)address);
            OK(uc_close(uc));
        }
    }
}

/* ---- debug registers ---- */

/* What DR6 and DR7 hold, whatever is written, and what they refuse. DR4 and
 * DR5 are the same registers as long as CR4.DE is 0. */
static void test_x86_debug_register_values(void)
{
    static const struct {
        const char *name;
        uc_cpu_x86 model;
        int place, reg;
        uint64_t value;
        bool refused; /* with #GP(0) at the instruction */
        uint64_t result;
    } cases[] = {
        {"DR6, no bit", INTEL, LONG_MODE, 6, 0, false, 0xffff0ff0},
        {"DR6, all bits", INTEL, LONG_MODE, 6, 0xffffffff, false, 0xffffefff},
        {"DR6, bit 32", INTEL, LONG_MODE, 6, 1ULL << 32, true, 0},
        {"DR6, bit 63", INTEL, LONG_MODE, 6, 1ULL << 63, true, 0},
        {"DR7, no bit", INTEL, LONG_MODE, 7, 0, false, 0x400},
        {"DR7, but GD", INTEL, LONG_MODE, 7, 0xffffdf00, false, 0xffff0f00},
        {"DR7, but GD, AMD", AMD, LONG_MODE, 7, 0xffffdf00, false, 0xffff0700},
        {"DR7, bit 32", INTEL, LONG_MODE, 7, 1ULL << 32, true, 0},
        {"DR7, bit 63, AMD", AMD, LONG_MODE, 7, 1ULL << 63, true, 0},
        {"DR4", INTEL, PROTECTED, 4, 0xffffffff, false, 0xffffefff},
        {"DR5", INTEL, PROTECTED, 5, 0xffffdf00, false, 0xffff0f00},
        {"DR4, bit 32", INTEL, LONG_MODE, 4, 1ULL << 32, true, 0},
        {"DR5, bit 32", INTEL, LONG_MODE, 5, 1ULL << 32, true, 0},
        {"DR3, any address", INTEL, LONG_MODE, 3, 1ULL << 47, false,
         1ULL << 47},
    };
    size_t i;
    int translated;

    for (i = 0; i < COUNT(cases); i++) {
        const bool wide = cases[i].place == LONG_MODE;
        const int reg = cases[i].reg;
        const int id = UC_X86_REG_DR0 + (reg == 4 || reg == 5 ? reg + 2 : reg);
        uint8_t code[20];
        size_t n = 0, at;

        /* mov (r|e)ax, value; mov drN, (r|e)ax; mov (r|e)bx, drN; hlt */
        if (wide) {
            code[n++] = 0x48;
        }
        code[n++] = 0xb8;
        memcpy(code + n, &cases[i].value, 8);
        n += wide ? 8 : 4;
        at = n;
        code[n++] = 0x0f;
        code[n++] = 0x23;
        code[n++] = (uint8_t)(0xc0 | reg << 3);
        code[n++] = 0x0f;
        code[n++] = 0x21;
        code[n++] = (uint8_t)(0xc3 | reg << 3);
        code[n++] = 0xf4;
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(cases[i].place, cases[i].model);
            const uint64_t before = read_register(uc, id);
            uint64_t address, after, result;
            uc_context *context;
            int number =
                run(uc, cases[i].place, translated != 0, code, n, &address);

            after = read_register(uc, id);
            result = read_general(uc, cases[i].place, UC_X86_REG_RBX,
                                  UC_X86_REG_EBX);
            if (cases[i].refused) {
                TEST_CHECK(number == 13 && address == at && after == before);
            } else {
                TEST_CHECK(number == -1 && address == n &&
                           result == cases[i].result &&
                           after == cases[i].result);
            }
            TEST_MSG("%s (%s): exception %d at +%d, reads %llx, the register "
                     "is %llx",
                     cases[i].name, translated ? "translated" : "first run",
                     number, (int)address, (unsigned long long)result,
                     (unsigned long long)after);

            /* written from outside */
            write_register(uc, id, cases[i].value);
            after = read_register(uc, id);
            TEST_CHECK(cases[i].refused || after == cases[i].result);
            TEST_MSG("%s, by the API: %llx", cases[i].name,
                     (unsigned long long)after);

            /* and into a saved state, which then goes in */
            write_register(uc, id, 0);
            OK(uc_context_alloc(uc, &context));
            OK(uc_context_save(uc, context));
            OK(uc_context_reg_write(context, id, &cases[i].value));
            OK(uc_context_restore(uc, context));
            after = read_register(uc, id);
            TEST_CHECK(cases[i].refused || after == cases[i].result);
            TEST_MSG("%s, by a context: %llx", cases[i].name,
                     (unsigned long long)after);
            OK(uc_context_free(context));
            OK(uc_close(uc));
        }
    }
}

/* The order of the faults of a MOV to or from a debug register. The general
 * detect fault of DR7.GD comes before the one for the privilege level and
 * before that for the value; #UD comes before all of them. */
static void test_x86_debug_register_faults(void)
{
    static const struct {
        const char *name;
        uint8_t code[4];
        int place;
        bool extensions; /* CR4.DE */
        bool detect;     /* DR7.GD */
        int number;
    } cases[] = {
        {"mov rax, dr0", {0x0f, 0x21, 0xc0}, LONG_MODE, false, true, 1},
        {"mov dr0, rax", {0x0f, 0x23, 0xc0}, LONG_MODE, false, true, 1},
        {"mov rax, dr7", {0x0f, 0x21, 0xf8}, LONG_MODE, true, true, 1},
        {"mov dr7, rax", {0x0f, 0x23, 0xf8}, LONG_MODE, false, true, 1},
        {"mov dr7, rax", {0x0f, 0x23, 0xf8}, LONG_MODE, false, false, 13},
        {"mov rax, dr4", {0x0f, 0x21, 0xe0}, LONG_MODE, false, true, 1},
        {"mov rax, dr4", {0x0f, 0x21, 0xe0}, LONG_MODE, true, true, 6},
        {"mov dr5, rax", {0x0f, 0x23, 0xe8}, LONG_MODE, true, false, 6},
        {"lock dr0", {0xf0, 0x0f, 0x21, 0xc0}, LONG_MODE, false, true, 6},
        {"mov rax, dr8", {0x44, 0x0f, 0x21, 0xc0}, LONG_MODE, false, true, 6},
        {"mov eax, dr0", {0x0f, 0x21, 0xc0}, PROTECTED, false, true, 1},
        {"mov eax, dr0", {0x0f, 0x21, 0xc0}, REAL_MODE, false, true, 1},
        {"mov rax, dr0", {0x0f, 0x21, 0xc0}, LONG_LEVEL3, false, false, 13},
        {"mov rax, dr0", {0x0f, 0x21, 0xc0}, LONG_LEVEL3, false, true, 1},
        {"mov dr7, rax", {0x0f, 0x23, 0xf8}, LONG_LEVEL3, false, true, 1},
        {"mov rax, dr4", {0x0f, 0x21, 0xe0}, LONG_LEVEL3, false, false, 13},
        {"mov rax, dr4", {0x0f, 0x21, 0xe0}, LONG_LEVEL3, true, false, 6},
        {"mov dr5, rax", {0x0f, 0x23, 0xe8}, LONG_LEVEL3, true, true, 6},
    };
    size_t i;
    int translated;

    for (i = 0; i < COUNT(cases); i++) {
        const int place = cases[i].place;
        const bool wide = place <= LONG_LEVEL3;
        const uint64_t dr7 = cases[i].detect ? 0x2400 : 0x400;
        /* a value that DR7 refuses */
        const uint64_t rax = wide ? 1ULL << 40 : 0x55;

        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(place, INTEL);
            uint64_t address, dr6_after, dr7_after, rax_after;
            int number;

            if (cases[i].extensions) {
                write_register(uc, UC_X86_REG_CR4, 0x28);
            }
            write_register(uc, UC_X86_REG_DR6, 0xffff4fff);
            write_register(uc, UC_X86_REG_DR7, dr7);
            write_register(uc, wide ? UC_X86_REG_RAX : UC_X86_REG_EAX, rax);
            number = run(uc, place, translated != 0, cases[i].code,
                         sizeof(cases[i].code), &address);
            dr6_after = read_register(uc, UC_X86_REG_DR6);
            dr7_after = read_register(uc, UC_X86_REG_DR7);
            rax_after = read_general(uc, place, UC_X86_REG_RAX, UC_X86_REG_EAX);
            /* the fault of DR7.GD says so in DR6, where it clears the bits of
             * the breakpoints, and lets its handler use the registers */
            TEST_CHECK(number == cases[i].number && address == 0 &&
                       rax_after == rax &&
                       dr6_after == (number == 1 ? 0xffff6ff0 : 0xffff4fff) &&
                       dr7_after == (number == 1 ? 0x400 : dr7));
            TEST_MSG("%s at place %d, DE %d, GD %d (%s): exception %d at +%d, "
                     "DR6 %llx, DR7 %llx",
                     cases[i].name, place, cases[i].extensions, cases[i].detect,
                     translated ? "translated" : "first run", number,
                     (int)address, (unsigned long long)dr6_after,
                     (unsigned long long)dr7_after);
            OK(uc_close(uc));
        }
    }
}

/* Each #DB lets its handler use the debug registers, INT 1 does not. DR6
 * names the breakpoints that are enabled. */
static void test_x86_debug_exceptions(void)
{
    static const struct {
        const char *name;
        uint8_t code[2];
        uint32_t flags, dr7;
        int number;
        uint64_t address, dr6_after, dr7_after;
    } cases[] = {
        {"a single step", {0x90, 0x90}, 0x102, 0x2400, 1, 1, 0xffff4ff0, 0x400},
        {"two breakpoints", {0x90, 0x90}, 2, 0x2424, 1, 1, 0xffff0ff6, 0x424},
        {"int1", {0xf1, 0x90}, 2, 0x2400, 1, 1, 0xffff0ff0, 0x400},
        {"int 1", {0xcd, 0x01}, 2, 0x2400, 1, 2, 0xffff0ff0, 0x2400},
        {"int3", {0xcc, 0x90}, 2, 0x2400, 3, 1, 0xffff0ff0, 0x2400},
    };
    size_t i;
    int k, translated;

    for (i = 0; i < COUNT(cases); i++) {
        for (translated = 0; translated < 2; translated++) {
            uc_engine *uc = setup(LONG_MODE, INTEL);
            uint64_t address, dr6, dr7;
            int number;

            /* all four at the second byte */
            for (k = 0; k < 4; k++) {
                write_register(uc, UC_X86_REG_DR0 + k, CODE + 1);
            }
            write_register(uc, UC_X86_REG_DR7, cases[i].dr7);
            write_register(uc, UC_X86_REG_EFLAGS, cases[i].flags);
            number = run(uc, LONG_MODE, translated != 0, cases[i].code,
                         sizeof(cases[i].code), &address);
            dr6 = read_register(uc, UC_X86_REG_DR6);
            dr7 = read_register(uc, UC_X86_REG_DR7);
            TEST_CHECK(number == cases[i].number &&
                       address == cases[i].address &&
                       dr6 == cases[i].dr6_after && dr7 == cases[i].dr7_after);
            TEST_MSG("%s (%s): exception %d at +%d, DR6 %llx, DR7 %llx",
                     cases[i].name, translated ? "translated" : "first run",
                     number, (int)address, (unsigned long long)dr6,
                     (unsigned long long)dr7);
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {
    {"test_x86_cr0_values", test_x86_cr0_values},
    {"test_x86_cr3_values", test_x86_cr3_values},
    {"test_x86_cr4_values", test_x86_cr4_values},
    {"test_x86_msr_values", test_x86_msr_values},
    {"test_x86_pae_directory_pointers", test_x86_pae_directory_pointers},
    {"test_x86_pae_directory_pointers_again",
     test_x86_pae_directory_pointers_again},
    {"test_x86_control_operand_of_32bit_code",
     test_x86_control_operand_of_32bit_code},
    {"test_x86_control_faults_at_level3", test_x86_control_faults_at_level3},
    {"test_x86_wrmsr_enables_the_next_instruction",
     test_x86_wrmsr_enables_the_next_instruction},
    {"test_x86_cr4_pke_and_a_page_in_use", test_x86_cr4_pke_and_a_page_in_use},
    {"test_x86_umip_and_pcid_are_reported",
     test_x86_umip_and_pcid_are_reported},
    {"test_x86_cpuid_leaves_of_one_vendor",
     test_x86_cpuid_leaves_of_one_vendor},
    {"test_x86_umip", test_x86_umip},
    {"test_x86_pcide", test_x86_pcide},
    {"test_x86_invpcid", test_x86_invpcid},
    {"test_x86_debug_register_values", test_x86_debug_register_values},
    {"test_x86_debug_register_faults", test_x86_debug_register_faults},
    {"test_x86_debug_exceptions", test_x86_debug_exceptions},
    {NULL, NULL},
};
