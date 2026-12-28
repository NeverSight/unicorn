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

/* An instruction of the guest that an intercept catches, in 64-bit code. */
static void test_x86_intercepts(void)
{
    enum {
        WriteCR0 = 0x110,
        WriteCR4 = 0x114,
        WriteCR8 = 0x118,
        SelectedCR0 = 0x165,
        Invd = 0x176,
        Wbinvd = 0x189,
        Xsetbv = 0x18d,
        All = -1, /* every intercept but those of the processor's own events */
    };
    static const char mov_cr0[] = "\x0f\x22\xc0\xf4"; /* mov cr0, rax; hlt */
    static const char mov_cr4[] = "\x0f\x22\xe0\xf4";
    static const char mov_cr8[] = "\x44\x0f\x22\xc0\xf4";
    static const char lmsw[] = "\x0f\x01\xf0\xf4"; /* lmsw ax */
    static const char clts[] = "\x0f\x06\xf4";
    static const char invd[] = "\x0f\x08\xf4";
    static const char wbinvd[] = "\x0f\x09\xf4";
    static const char xsetbv[] = "\x0f\x01\xd1\xf4";
    const uint64_t cr0 = 0x80000011;
    static const struct {
        const char *name, *code;
        uint64_t rax;
        uint64_t cr4;
        int caught[2]; /* the intercepts that are on */
        int number;    /* what is told, -1 for a guest that goes on */
    } cases[] = {
        {"invd", invd, 0, 0x20, {Invd, 0}, Invd},
        {"invd, wbinvd's intercept", invd, 0, 0x20, {Wbinvd, 0}, -1},
        {"wbinvd", wbinvd, 0, 0x20, {Wbinvd, 0}, Wbinvd},
        {"wbinvd, invd's intercept", wbinvd, 0, 0x20, {Invd, 0}, -1},
        /* a write that changes more than TS and MP */
        {"cr0.NE", mov_cr0, 0x80000031, 0x20, {SelectedCR0, 0}, SelectedCR0},
        {"cr0.TS", mov_cr0, 0x80000019, 0x20, {SelectedCR0, 0}, -1},
        {"cr0.MP", mov_cr0, 0x80000013, 0x20, {SelectedCR0, 0}, -1},
        {"cr0, nothing new", mov_cr0, 0x80000011, 0x20, {SelectedCR0, 0}, -1},
        {"both", mov_cr0, 0x80000031, 0x20, {SelectedCR0, WriteCR0}, WriteCR0},
        {"lmsw, nothing new", lmsw, 0x11, 0x20, {SelectedCR0, 0}, SelectedCR0},
        {"clts", clts, 0, 0x20, {SelectedCR0, 0}, -1},
        {"clts, all writes", clts, 0, 0x20, {WriteCR0, 0}, WriteCR0},
        /* faults come first */
        {"cr0, bad", mov_cr0, 0x1080000011, 0x20, {SelectedCR0, WriteCR0}, 13},
        {"cr4, bad", mov_cr4, 1ULL << 40, 0x20, {WriteCR4, 0}, 13},
        {"cr4", mov_cr4, 0x20, 0x20, {WriteCR4, 0}, WriteCR4},
        {"cr8, bad", mov_cr8, 0x10, 0x20, {WriteCR8, 0}, 13},
        {"cr8", mov_cr8, 1, 0x20, {WriteCR8, 0}, WriteCR8},
        /* but not of XSETBV (RCX is 0, and EAX without the FPU is wrong) */
        {"xsetbv, bad", xsetbv, 0, 0x40020, {Xsetbv, 0}, Xsetbv},
        {"xsetbv, bad, not caught", xsetbv, 0, 0x40020, {0, 0}, 13},
        {"xsetbv", xsetbv, 7, 0x40020, {0, 0}, -1},
        {"xsetbv without CR4.OSXSAVE", xsetbv, 7, 0x20, {Xsetbv, 0}, 6},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const size_t size = strlen(cases[i].code + 3) + 3;
        const guest_state g = {LongMode, cr0, Tables, cases[i].cr4, 0xa9b};
        uc_engine *uc =
            open_host(UC_MODE_64, LongMode, &g, cases[i].code, size);
        int number = -1;
        uint64_t pc;
        uc_hook hook;
        uc_err err;

        for (int j = 0; j < 2; j++) {
            const int code = cases[i].caught[j] - 0x100;

            if (code >= 0x60) { /* among the 64 of all instructions */
                put(uc, Control + 0xc, 1ULL << (code - 0x60), 8);
            } else if (code >= 0) {
                put(uc, Control + 2, 1 << (code - 0x10), 2);
            }
        }
        put(uc, Control + 0x5f8, cases[i].rax, 8);
        put(uc, Tables, (Tables + 0x1000) | 7, 8);
        put(uc, Tables + 0x1000, 0x87, 8); /* a page of 1 GB */
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &number, 1, 0));
        err = uc_emu_start(uc, Host, 0, 0, 0);
        if (err == UC_ERR_INSN_INVALID) {
            number = 6;
        } else {
            OK(err);
        }
        pc = get_reg(uc, UC_X86_REG_RIP) - Guest;
        TEST_CHECK(number == cases[i].number && pc == (number < 0 ? size : 0));
        TEST_MSG("%s: interrupt %x at +%d", cases[i].name, number, (int)pc);
        OK(uc_close(uc));
    }
}

/* The guest has the control registers of its control block, whatever mode the
 * host is in. */
static void test_x86_control_registers_of_a_guest(void)
{
    /* mov rax, cr0; mov rbx, cr3; mov rcx, cr4; hlt */
    static const char code[] = "\x0f\x20\xc0\x0f\x20\xdb\x0f\x20\xe1\xf4";
    const guest_state g = {LongMode, 0x80010011, Tables, 0x620, 0xa9b};

    for (int pae = 0; pae < 2; pae++) {
        const char *name = pae ? "a host with PAE" : "a host without PAE";
        uc_engine *uc =
            open_host(UC_MODE_64, LongMode, &g, code, sizeof(code) - 1);

        set_reg(uc, UC_X86_REG_CR4, pae ? 0x20 : 0);
        put(uc, Tables, (Tables + 0x1000) | 7, 8);
        put(uc, Tables + 0x1000, 0x87, 8);
        run_guest(uc, name, sizeof(code) - 1);
        expect(name, "CR0", get_reg(uc, UC_X86_REG_RAX), g.cr0);
        expect(name, "CR3", get_reg(uc, UC_X86_REG_RBX), g.cr3);
        expect(name, "CR4", get_reg(uc, UC_X86_REG_RCX), g.cr4);
        OK(uc_close(uc));
    }
}

/* VMRUN, VMLOAD and VMSAVE want the address of a page that the processor has
 * (40 bits here), and so does the MSR with that of the host's save area. */
static void test_x86_control_block_addresses(void)
{
    static const struct {
        const char *name, *code;
        size_t size;
        uint64_t rax;
        bool refused;
    } cases[] = {
        {"vmrun", "\x0f\x01\xd8", 3, Control + 8, true},
        {"vmrun", "\x0f\x01\xd8", 3, Control | 1ULL << 40, true},
        {"vmrun", "\x0f\x01\xd8", 3, Control | 1ULL << 63, true},
        /* with 32 address bits */
        {"vmrun", "\x67\x0f\x01\xd8", 4, Control | 1ULL << 40, false},
        {"vmload", "\x0f\x01\xda\xf4", 4, Control + 0x800, true},
        {"vmload", "\x0f\x01\xda\xf4", 4, Control | 1ULL << 40, true},
        {"vmload", "\x0f\x01\xda\xf4", 4, Control, false},
        {"vmsave", "\x0f\x01\xdb\xf4", 4, Control + 1, true},
        {"vmsave", "\x0f\x01\xdb\xf4", 4, Control | 1ULL << 52, true},
        {"vmsave", "\x0f\x01\xdb\xf4", 4, Control, false},
        /* mov ecx, 0xc0010117; wrmsr; hlt */
        {"wrmsr", "\xb9\x17\x01\x01\xc0\x0f\x30\xf4", 8, SaveArea + 0x10, true},
        {"wrmsr", "\xb9\x17\x01\x01\xc0\x0f\x30\xf4", 8, 0x100ULL << 32, true},
        {"wrmsr", "\xb9\x17\x01\x01\xc0\x0f\x30\xf4", 8, SaveArea, false},
    };
    const guest_state g = {LongMode, 0x80000011, Tables, 0x20, 0xa9b};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const uint64_t fault = cases[i].name[0] == 'w' ? 5 : 0;
        uc_engine *uc = open_host(UC_MODE_64, LongMode, &g, "\xf4", 1);
        int number = -1;
        uint64_t pc;
        uc_hook hook;

        put(uc, Tables, (Tables + 0x1000) | 7, 8);
        put(uc, Tables + 0x1000, 0x87, 8);
        OK(uc_mem_write(uc, Host, cases[i].code, cases[i].size));
        set_reg(uc, UC_X86_REG_RAX, cases[i].rax);
        set_reg(uc, UC_X86_REG_RDX, cases[i].rax >> 32);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &number, 1, 0));
        OK(uc_emu_start(uc, Host, 0, 0, 0));
        pc = get_reg(uc, UC_X86_REG_RIP);
        TEST_CHECK(cases[i].refused ? number == 13 && pc == Host + fault
                                    : number == -1);
        TEST_MSG("%s of %llx: interrupt %d at %llx", cases[i].name,
                 (unsigned long long)cases[i].rax, number,
                 (unsigned long long)pc);
        OK(uc_close(uc));
    }
}

/* A segment's base is extended from the highest bit of a linear address. */
static void test_x86_bases_in_a_control_block(void)
{
    static const struct {
        uint64_t base, loaded;
    } cases[] = {
        {0x0000800000000000, 0xffff800000000000},
        {0x1234000000005000, 0x5000},
        {0x7fff800012345000, 0xffff800012345000},
        {0x00007ffffffff000, 0x00007ffffffff000},
    };
    /* vmload; swapgs; hlt */
    static const char vmload[] = "\x0f\x01\xda\x0f\x01\xf8\xf4";
    const guest_state g = {LongMode, 0x80000011, Tables, 0x20, 0xa9b};
    const char *name = "vmload";

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_host(UC_MODE_64, LongMode, &g, "\xf4", 1);
        uint8_t block[0x1000];

        OK(uc_mem_write(uc, Host, vmload, sizeof(vmload) - 1));
        put(uc, Control + 0x448, cases[i].base, 8); /* FS */
        put(uc, Control + 0x458, 0x1000, 8);        /* GS */
        put(uc, Control + 0x620, cases[i].base, 8); /* the GS of the system */
        OK(uc_emu_start(uc, Host, 0, 0, 0));
        expect(name, "the base of FS", get_reg(uc, UC_X86_REG_FS_BASE),
               cases[i].loaded);
        expect(name, "the base of GS behind SWAPGS",
               get_reg(uc, UC_X86_REG_GS_BASE), cases[i].loaded);
        /* VMSAVE tells what the processor holds. */
        memset(block, 0, sizeof(block));
        OK(uc_mem_write(uc, Control, block, sizeof(block)));
        OK(uc_mem_write(uc, Host, "\x0f\x01\xdb\xf4", 4));
        OK(uc_ctl_remove_cache(uc, Host, Host + 4));
        OK(uc_emu_start(uc, Host, 0, 0, 0));
        expect(name, "the base of FS saved", get(uc, Control + 0x448, 8),
               cases[i].loaded);
        OK(uc_close(uc));
    }
}

/* A virtual interrupt waits until its priority is above the task priority of
 * the guest, unless it ignores that. It goes through the guest's own table. */
static void test_x86_virtual_interrupts(void)
{
    enum {
        Pending = 1 << 8,
        Priority = 1 << 16,
        IgnoresTask = 1 << 20,
        Masking = 1 << 24,
        Vector = 0x31,
        Interrupts = 0x40000, /* the guest's descriptor table */
        Globals = 0x41000,
        Handler = 0x3000,
    };
    /* nop; nop; mov cr8, rax; nop; nop; hlt */
    static const char code[] = "\x90\x90\x44\x0f\x22\xc0\x90\x90\xf4";
    static const struct {
        const char *name;
        uint32_t control;
        uint64_t rax;
        int at; /* the instruction in front of which the interrupt comes */
    } cases[] = {
        {"a higher priority", Pending | 6 * Priority | Masking | 5, 5, 0},
        {"the same priority", Pending | 5 * Priority | Masking | 5, 5, -1},
        {"a lower priority", Pending | 1 * Priority | Masking | 5, 5, -1},
        {"a priority that is lowered", Pending | 3 * Priority | Masking | 5, 2,
         6},
        {"one that ignores priorities", Pending | IgnoresTask | Masking | 15,
         15, 0},
        {"the guest writes the system's CR8", Pending | 3 * Priority | 5, 0, 6},
        {"the guest leaves the system's CR8", Pending | 3 * Priority | 5, 9,
         -1},
        {"none pending", 6 * Priority | Masking | 5, 0, -1},
    };
    const guest_state g = {LongMode, 0x80000011, Tables, 0x20, 0xa9b};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc =
            open_host(UC_MODE_64, LongMode, &g, code, sizeof(code) - 1);
        const char *name = cases[i].name;
        int number = -1;
        uint64_t pc, rsp;
        uc_hook hook;

        put(uc, Tables, (Tables + 0x1000) | 7, 8);
        put(uc, Tables + 0x1000, 0x87, 8);
        put(uc, Globals + 8, 0x00209b0000000000, 8); /* 64-bit code */
        put(uc, Globals + 16, 0x0000930000000000, 8);
        put(uc, Interrupts + 16 * Vector, 0x00008e0000080000 | Handler, 8);
        put(uc, Handler, 0xf4, 1);
        put(uc, Control + 0x464, 0xff, 4); /* GDTR */
        put(uc, Control + 0x468, Globals, 8);
        put(uc, Control + 0x484, 0xfff, 4); /* IDTR */
        put(uc, Control + 0x488, Interrupts, 8);
        put(uc, Control + 0x60, cases[i].control, 4);
        put(uc, Control + 0x64, Vector, 4);
        put(uc, Control + 0x570, 0x202, 8); /* interrupts are enabled */
        put(uc, Control + 0x5f8, cases[i].rax, 8);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, &number, 1, 0));
        OK(uc_emu_start(uc, Host, 0, 0, 0));
        pc = get_reg(uc, UC_X86_REG_RIP);
        rsp = get_reg(uc, UC_X86_REG_RSP);
        if (cases[i].at < 0) {
            expect(name, "the end of the guest", pc, Guest + sizeof(code) - 1);
        } else {
            expect(name, "the end of the handler", pc, Handler + 1);
            expect(name, "the address that it returns to", get(uc, rsp, 8),
                   Guest + cases[i].at);
        }
        expect(name, "the interrupt told", (uint32_t)number, UINT32_MAX);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_x86_nested_tables", test_x86_nested_tables},
             {"test_x86_nested_large_page", test_x86_nested_large_page},
             {"test_x86_nested_breakpoints", test_x86_nested_breakpoints},
             {"test_x86_intercepted_debug_register",
              test_x86_intercepted_debug_register},
             {"test_x86_intercepts", test_x86_intercepts},
             {"test_x86_control_registers_of_a_guest",
              test_x86_control_registers_of_a_guest},
             {"test_x86_control_block_addresses",
              test_x86_control_block_addresses},
             {"test_x86_bases_in_a_control_block",
              test_x86_bases_in_a_control_block},
             {"test_x86_virtual_interrupts", test_x86_virtual_interrupts},
             {NULL, NULL}};
