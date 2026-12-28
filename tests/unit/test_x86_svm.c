/* Original tests of AMD's virtual machines, NeverD contributors, 2026-12-28.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* VMRUN enters the guest that a control block describes; what ends the guest
 * is told as an interrupt from 0x100 up. The guests here end with HLT. */
enum {
    Host = 0x1000,
    Guest = 0x2000,
    Data = 0x5000,
    Written = 0x6000,
    SaveArea = 0x10000,
    Control = 0x11000,
    Nested = 0x20000, /* the tables of the host for the guest */
    Tables = 0x30000, /* the guest's own */
    Size = 0x100000
};

enum { SVME = 0x1000, LongMode = 0x500, NXE = 0x800 };
enum { Accessed = 0x20, Dirty = 0x40 };

typedef struct {
    uint64_t efer, cr0, cr3, cr4;
    unsigned cs_attrib;
} guest_state;

static void put(uc_engine *uc, uint64_t at, uint64_t value, size_t size)
{
    OK(uc_mem_write(uc, at, &value, size));
}

static uint64_t get(uc_engine *uc, uint64_t at, size_t size)
{
    uint64_t value = 0;

    OK(uc_mem_read(uc, at, &value, size));
    return value;
}

static void set_reg(uc_engine *uc, int reg, uint64_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static uint64_t get_reg(uc_engine *uc, int reg)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, reg, &value));
    return value;
}

static void set_msr(uc_engine *uc, uint32_t index, uint64_t value)
{
    uc_x86_msr msr = {index, value};

    OK(uc_reg_write(uc, UC_X86_REG_MSR, &msr));
}

/* A host at privilege level 0 in flat memory, and the control block of a
 * guest with flat segments. */
static uc_engine *open_host(uc_mode mode, uint64_t efer, const guest_state *g,
                            const char *code, size_t size)
{
    static const char vmrun[] = "\x0f\x01\xd8";
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_X86_EPYC));
    OK(uc_mem_map(uc, 0, Size, UC_PROT_ALL));
    set_msr(uc, 0xc0000080, efer | SVME);
    set_msr(uc, 0xc0010117, SaveArea);
    OK(uc_mem_write(uc, Host, vmrun, 3));
    OK(uc_mem_write(uc, Guest, code, size));
    for (int i = 0; i < 4; i++) { /* ES, CS, SS and DS */
        put(uc, Control + 0x400 + 16 * i, i == 1 ? 0x08 : 0x10, 2);
        put(uc, Control + 0x402 + 16 * i, i == 1 ? g->cs_attrib : 0xc93, 2);
        put(uc, Control + 0x404 + 16 * i, 0xffffffff, 4);
    }
    put(uc, Control + 0x4d0, g->efer | SVME, 8);
    put(uc, Control + 0x548, g->cr4, 8);
    put(uc, Control + 0x550, g->cr3, 8);
    put(uc, Control + 0x558, g->cr0, 8);
    put(uc, Control + 0x560, 0x400, 8);
    put(uc, Control + 0x568, 0xffff0ff0, 8);
    put(uc, Control + 0x570, 2, 8);
    put(uc, Control + 0x578, Guest, 8);
    put(uc, Control + 0x5d8, 0x8000, 8);
    set_reg(uc, UC_X86_REG_EAX, Control);
    return uc;
}

static void on_interrupt(uc_engine *uc, uint32_t number, void *data)
{
    *(int *)data = number;
    OK(uc_emu_stop(uc));
}

/* runs the guest to its HLT */
static void run_guest(uc_engine *uc, const char *name, unsigned size)
{
    int number = -1;
    uint64_t pc;
    uc_hook hook;

    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &number, 1, 0));
    OK(uc_emu_start(uc, Host, 0, 0, 0));
    pc = get_reg(uc, UC_X86_REG_EIP);
    TEST_CHECK(number == -1 && pc == Guest + size);
    TEST_MSG("%s: the guest ends at +%x with the interrupt %x", name,
             (unsigned)(pc - Guest), number);
    OK(uc_hook_del(uc, hook));
}

static void expect(const char *name, const char *what, uint64_t is,
                   uint64_t should)
{
    TEST_CHECK(is == should);
    TEST_MSG("%s: %s is %llx, not %llx", name, what, (unsigned long long)is,
             (unsigned long long)should);
}

/* The tables of the guest lie in pages that the host's tables do not let it
 * execute: the walk of the guest's tables reads them all the same. It marks
 * the entries of the host's tables as accessed, and as dirty for a write; the
 * walk of the guest's tables counts as a write. */
static void test_x86_nested_tables(void)
{
    /* mov eax, [0x5000]; mov [0x6000], eax; hlt */
    static const char code[] = "\x8b\x04\x25\x00\x50\x00\x00"
                               "\x89\x04\x25\x00\x60\x00\x00\xf4";
    const uint64_t no_execute = 1ULL << 63;
    const guest_state g = {LongMode | NXE, 0x80000011, Tables, 0x20, 0xa9b};
    const uint64_t last = Nested + 0x3000;
    const char *name = "long mode in long mode";
    uc_engine *uc =
        open_host(UC_MODE_64, LongMode | NXE, &g, code, sizeof(code) - 1);

    set_reg(uc, UC_X86_REG_CR4, 0x20);
    put(uc, Control + 0x90, 1, 8);
    put(uc, Control + 0xb0, Nested, 8);
    for (int i = 0; i < 3; i++) {
        put(uc, Nested + 0x1000 * i, (Nested + 0x1000 * (i + 1)) | 7, 8);
    }
    for (int i = 0; i < Size >> 12; i++) {
        put(uc, last + 8 * i, i << 12 | 7, 8);
    }
    put(uc, last + 8 * (Tables >> 12), no_execute | Tables | 7, 8);
    put(uc, Tables, (Tables + 0x1000) | 7, 8);
    put(uc, Tables + 0x1000, 0x87, 8); /* a page of 1 GB */
    put(uc, Data, 0x12345678, 4);
    run_guest(uc, name, sizeof(code) - 1);
    expect(name, "what the guest has copied", get(uc, Written, 4), 0x12345678);
    expect(name, "the entry of the guest's table",
           get(uc, last + 8 * (Tables >> 12), 8),
           no_execute | Tables | 7 | Accessed | Dirty);
    expect(name, "the entry of the code", get(uc, last + 8 * (Guest >> 12), 8),
           Guest | 7 | Accessed);
    expect(name, "the entry of the page read",
           get(uc, last + 8 * (Data >> 12), 8), Data | 7 | Accessed);
    expect(name, "the entry of the page written",
           get(uc, last + 8 * (Written >> 12), 8),
           Written | 7 | Accessed | Dirty);
    expect(name, "the entry of a page that is not used",
           get(uc, last + 8 * 7, 8), 7 << 12 | 7);
    OK(uc_close(uc));
}

/* The host's CR4.PSE says whether an entry of its tables maps 4 MB, whatever
 * the guest has in its own CR4. */
static void test_x86_nested_large_page(void)
{
    static const char code[] = "\xa1\x00\x50\x00\x00\xf4"; /* mov eax, [..] */
    const guest_state g = {0, 0x11, 0, 0, 0xc9b};
    const char *name = "no paging in legacy mode";
    uc_engine *uc = open_host(UC_MODE_32, 0, &g, code, sizeof(code) - 1);

    set_reg(uc, UC_X86_REG_CR4, 0x10);
    put(uc, Control + 0x90, 1, 8);
    put(uc, Control + 0xb0, Nested, 8);
    put(uc, Nested, 0x87, 4);
    put(uc, Data, 0x12345678, 4);
    run_guest(uc, name, sizeof(code) - 1);
    expect(name, "what the guest has read", get_reg(uc, UC_X86_REG_EAX),
           0x12345678);
    expect(name, "the entry of the page", get(uc, Nested, 4), 0x87 | Accessed);
    OK(uc_close(uc));
}

/* A guest starts with the breakpoints of its own DR7, not with those that the
 * host has enabled. */
static void test_x86_nested_breakpoints(void)
{
    static const char code[] = "\x90\x90\xf4"; /* nop; nop; hlt */
    const guest_state g = {0, 0x11, 0, 0, 0xc9b};

    for (int guest = 0; guest < 2; guest++) {
        uc_engine *uc = open_host(UC_MODE_32, 0, &g, code, sizeof(code) - 1);
        int number = -1;
        uint64_t pc;
        uc_hook hook;

        set_reg(uc, UC_X86_REG_DR0, Guest + 1);
        set_reg(uc, UC_X86_REG_DR7, guest ? 0x400 : 0x401);
        put(uc, Control + 0x560, guest ? 0x401 : 0x400, 8);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &number, 1, 0));
        OK(uc_emu_start(uc, Host, 0, 0, 0));
        pc = get_reg(uc, UC_X86_REG_EIP);
        TEST_CHECK(number == (guest ? 1 : -1) && pc == Guest + (guest ? 1 : 3));
        TEST_MSG("enabled by the %s: interrupt %x at +%d",
                 guest ? "guest" : "host", number, (int)(pc - Guest));
        OK(uc_close(uc));
    }
}

/* The faults of a MOV to a debug register come before its intercept. */
static void test_x86_intercepted_debug_register(void)
{
    static const char code[] = "\x0f\x23\xf8\xf4"; /* mov dr7, rax; hlt */
    static const struct {
        uint64_t rax, dr7;
        int number;
    } cases[] = {
        {0, 0x400, 0x137},       /* the exit for a write of DR7 */
        {1ULL << 32, 0x400, 13}, /* #GP(0) */
        {0, 0x2400, 1},          /* #DB for DR7.GD */
    };
    const guest_state g = {LongMode, 0x80000011, Tables, 0x20, 0xa9b};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc =
            open_host(UC_MODE_64, LongMode, &g, code, sizeof(code) - 1);
        int number = -1;
        uint64_t pc;
        uc_hook hook;

        put(uc, Control + 6, 1 << 7, 2);
        put(uc, Control + 0x560, cases[i].dr7, 8);
        put(uc, Control + 0x5f8, cases[i].rax, 8);
        put(uc, Tables, (Tables + 0x1000) | 7, 8);
        put(uc, Tables + 0x1000, 0x87, 8); /* a page of 1 GB */
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &number, 1, 0));
        OK(uc_emu_start(uc, Host, 0, 0, 0));
        pc = get_reg(uc, UC_X86_REG_RIP);
        TEST_CHECK(number == cases[i].number && pc == Guest);
        TEST_MSG("rax %llx, DR7 %llx: interrupt %x at +%d",
                 (unsigned long long)cases[i].rax,
                 (unsigned long long)cases[i].dr7, number, (int)(pc - Guest));
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_x86_nested_tables", test_x86_nested_tables},
             {"test_x86_nested_large_page", test_x86_nested_large_page},
             {"test_x86_nested_breakpoints", test_x86_nested_breakpoints},
             {"test_x86_intercepted_debug_register",
              test_x86_intercepted_debug_register},
             {NULL, NULL}};
