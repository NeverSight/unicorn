/* Original tests of task switches, NeverD contributors, 2026-12-28. Licensed
 * under the same terms as the Unicorn unit tests.
 *
 * The expected values come from chapter 10 of volume 3 of Intel's manual. */
#include "unicorn_test.h"

/* A flat protected mode with a 32-bit task, which is the current one, and two
 * others, one with a 16-bit and one with a 32-bit TSS. */
enum {
    Gdt = 0x1000,
    Ldt = 0x1100,
    Start = 0x2000, /* of the other tasks: a HLT */
    OldTss = 0x3000,
    Tss16 = 0x4000,
    Tss32 = 0x4800,
    Code = 0x5000,
    Data = 0x6000,
    Stack = 0x8000,
    NewStack = 0x9000,
    Size = 0x10000
};

/* selectors */
enum {
    Code0 = 0x08,
    Data0 = 0x10,
    OldTask = 0x18,
    Task16 = 0x20,
    Task32 = 0x28,
    Gate = 0x30,      /* to Task32 */
    LocalGate = 0x38, /* to selector 0x2c of the LDT */
    LdtEntry = 0x40,
    Data0Fresh = 0x48, /* not accessed yet, as the next */
    Code0Fresh = 0x50,
    Conforming = 0x58,
    Data3 = 0x60,
    Absent = 0x68, /* a data segment that is not present */
    Code3 = 0x70,
    Short = 0x78, /* code of 0x1000 bytes */
    End = 0x80
};

enum {
    Busy = 2,
    Present = 0x80,
    AvailableTss16 = 1,
    AvailableTss32 = 9,
    TaskGate = 5,
    LdtType = 2,
    TaskSwitched = 8, /* CR0 */
    Nested = 0x4000   /* EFLAGS */
};

/* access: the byte with the type; the high bits are G and D */
static uint64_t descriptor(uint32_t base, uint32_t limit, uint32_t access,
                           bool wide)
{
    if (limit > 0xfffff) {
        limit >>= 12;
        access |= 0x8000;
    }
    if (wide) {
        access |= 0x4000;
    }
    return (limit & 0xffff) | ((uint64_t)(base & 0xffffff) << 16) |
           ((uint64_t)access << 40) | ((uint64_t)(limit >> 16) << 48) |
           ((uint64_t)(base >> 24) << 56);
}

static void put(uc_engine *uc, uint64_t address, uint64_t value, size_t size)
{
    OK(uc_mem_write(uc, address, &value, size));
}

static uint64_t get(uc_engine *uc, uint64_t address, size_t size)
{
    uint64_t value = 0;

    OK(uc_mem_read(uc, address, &value, size));
    return value;
}

static uint32_t reg(uc_engine *uc, int id)
{
    uint64_t value = 0;

    OK(uc_reg_read(uc, id, &value));
    return (uint32_t)value;
}

static void set(uc_engine *uc, int id, uint32_t value)
{
    uint64_t wide = value;

    OK(uc_reg_write(uc, id, &wide));
}

static uint32_t task(uc_engine *uc)
{
    uc_x86_mmr tr;

    OK(uc_reg_read(uc, UC_X86_REG_TR, &tr));
    return tr.selector;
}

static const int registers[8] = {
    UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EBX,
    UC_X86_REG_ESP, UC_X86_REG_EBP, UC_X86_REG_ESI, UC_X86_REG_EDI,
};

/* The TSSs hold values that tell their fields apart. */
static void fill_tss32(uc_engine *uc, uint32_t at, uint32_t eip, uint32_t tag)
{
    for (int i = 0; i < 0x80; i += 4) {
        put(uc, at + i, 0xeeee0000 + i, 4);
    }
    put(uc, at + 0x20, eip, 4);
    put(uc, at + 0x24, 2, 4);
    for (int i = 0; i < 8; i++) {
        put(uc, at + 0x28 + 4 * i, tag + i, 4);
    }
    put(uc, at + 0x38, NewStack, 4);
    for (int i = 0; i < 6; i++) {
        put(uc, at + 0x48 + 4 * i, i == 1 ? Code0 : Data0, 4);
    }
    put(uc, at + 0x60, 0, 4);
    put(uc, at + 0x64, 0, 4);
}

static void fill_tss16(uc_engine *uc, uint32_t at)
{
    for (int i = 0; i < 0x40; i += 2) {
        put(uc, at + i, 0xcc00 + i, 2);
    }
    put(uc, at + 0x0e, Start, 2);
    put(uc, at + 0x10, 2, 2);
    for (int i = 0; i < 8; i++) {
        put(uc, at + 0x12 + 2 * i, 0x1600 + i, 2);
    }
    put(uc, at + 0x1a, NewStack, 2);
    put(uc, at + 0x22, Data3, 2);
    put(uc, at + 0x24, Code0, 2);
    put(uc, at + 0x26, Data0, 2);
    put(uc, at + 0x28, Data0Fresh, 2);
    put(uc, at + 0x2a, LdtEntry, 2);
}

static uc_engine *open_tasks(bool translated)
{
    static const uint8_t load_task[] = {0x66, 0xb8, OldTask, 0,
                                        0x0f, 0x00, 0xd8,    0xf4};
    uint64_t gdt[End / 8] = {0}, unreachable = 0xfff0;
    uc_x86_mmr gdtr = {0, Gdt, sizeof(gdt) - 1, 0};
    uc_engine *uc;

    gdt[Code0 / 8] = descriptor(0, 0xffffffff, 0x9b, true);
    gdt[Data0 / 8] = descriptor(0, 0xffffffff, 0x93, true);
    gdt[OldTask / 8] = descriptor(OldTss, 0x67, Present | AvailableTss32, 0);
    gdt[Task16 / 8] = descriptor(Tss16, 0x2b, Present | AvailableTss16, 0);
    gdt[Task32 / 8] = descriptor(Tss32, 0x67, Present | AvailableTss32, 0);
    gdt[Gate / 8] =
        ((uint64_t)Task32 << 16) | ((uint64_t)(Present | TaskGate) << 40);
    gdt[LocalGate / 8] =
        ((uint64_t)(Task32 | 4) << 16) | ((uint64_t)(Present | TaskGate) << 40);
    gdt[LdtEntry / 8] = descriptor(Ldt, 0xff, Present | LdtType, false);
    gdt[Data0Fresh / 8] = descriptor(0, 0xffffffff, 0x92, true);
    gdt[Code0Fresh / 8] = descriptor(0, 0xffffffff, 0x9a, true);
    gdt[Conforming / 8] = descriptor(0, 0xffffffff, 0x9e, true);
    gdt[Data3 / 8] = descriptor(0, 0xffffffff, 0xf3, true);
    gdt[Absent / 8] = descriptor(0, 0xffffffff, 0x13, true);
    gdt[Code3 / 8] = descriptor(0, 0xffffffff, 0xfb, true);
    gdt[Short / 8] = descriptor(0, 0xfff, 0x9b, true);
    OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0, Size, UC_PROT_ALL));
    OK(uc_mem_write(uc, Gdt, gdt, sizeof(gdt)));
    OK(uc_reg_write(uc, UC_X86_REG_GDTR, &gdtr));
    set(uc, UC_X86_REG_CS, Code0);
    set(uc, UC_X86_REG_SS, Data0);
    set(uc, UC_X86_REG_DS, Data0);
    set(uc, UC_X86_REG_ES, Data0);
    set(uc, UC_X86_REG_FS, 0);
    set(uc, UC_X86_REG_GS, 0);
    if (translated) {
        OK(uc_ctl_exits_enable(uc));
        OK(uc_ctl_set_exits(uc, &unreachable, 1));
    }
    OK(uc_mem_write(uc, Data, load_task, sizeof(load_task)));
    OK(uc_emu_start(uc, Data, unreachable, 0, 0));
    put(uc, Start, 0xf4, 1);
    fill_tss32(uc, OldTss, 0x7777, 0xaaaa0000);
    fill_tss32(uc, Tss32, Start, 0x32320000);
    fill_tss16(uc, Tss16);
    for (int i = 0; i < 8; i++) {
        set(uc, registers[i], 0x51510000 + 0x101 * i);
    }
    set(uc, UC_X86_REG_ESP, Stack);
    return uc;
}

typedef struct {
    uint32_t number, eip;
} Trap;

static void on_interrupt(uc_engine *uc, uint32_t number, void *data)
{
    Trap *trap = data;

    trap->number = number;
    trap->eip = reg(uc, UC_X86_REG_EIP);
    OK(uc_emu_stop(uc));
}

/* the number of the exception that ends the run, or -1 */
static int run(uc_engine *uc, uint32_t start, Trap *trap)
{
    uc_hook hook;

    trap->number = -1;
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, trap, 1, 0));
    OK(uc_emu_start(uc, start, 0xfff0, 0, 0));
    OK(uc_hook_del(uc, hook));
    return (int)trap->number;
}

/* jmp or call to a selector */
static void put_transfer(uc_engine *uc, uint8_t opcode, uint32_t selector)
{
    uint8_t code[8] = {opcode, 0x44, 0x33, 0x22, 0x11, 0, 0, 0xf4};

    code[5] = (uint8_t)selector;
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
}

/* code that runs once, and translated code */
#define EACH_WAY(uc, body)                                                     \
    for (int way = 0; way < 2; way++) {                                        \
        uc_engine *uc = open_tasks(way != 0);                                  \
                                                                               \
        body;                                                                  \
        OK(uc_close(uc));                                                      \
    }

/* A 16-bit TSS has 16 bits for each register and four segment registers. Each
 * task is saved in the format of its own TSS. */
static void switch_to_16bit(uc_engine *uc)
{
    static const uint8_t back[] = {0x66, 0xb8, 0x34, 0x12, /* mov ax, 0x1234 */
                                   0xea, 0,    0,    0,    0, OldTask, 0};
    uc_x86_mmr ldtr;
    Trap trap;

    OK(uc_mem_write(uc, Start + 1, back, sizeof(back)));
    put_transfer(uc, 0xea, Task16);
    TEST_CHECK(run(uc, Code, &trap) == -1);
    TEST_MSG("exception %d", (int)trap.number);
    TEST_CHECK(reg(uc, UC_X86_REG_EIP) == Start + 1);
    TEST_CHECK(reg(uc, UC_X86_REG_CS) == Code0);
    TEST_CHECK(reg(uc, UC_X86_REG_SS) == Data0);
    TEST_CHECK(reg(uc, UC_X86_REG_DS) == Data0Fresh);
    TEST_CHECK(reg(uc, UC_X86_REG_ES) == Data3);
    TEST_CHECK(reg(uc, UC_X86_REG_FS) == 0 && reg(uc, UC_X86_REG_GS) == 0);
    for (int i = 0; i < 8; i++) {
        const uint32_t want = i == 4 ? NewStack : 0x1600 + i;

        TEST_CHECK((reg(uc, registers[i]) & 0xffff) == want);
        TEST_MSG("register %d: %x", i, reg(uc, registers[i]));
    }
    OK(uc_reg_read(uc, UC_X86_REG_LDTR, &ldtr));
    TEST_CHECK(ldtr.selector == LdtEntry && ldtr.base == Ldt);
    TEST_CHECK(task(uc) == Task16);
    TEST_CHECK((reg(uc, UC_X86_REG_CR0) & TaskSwitched) != 0);

    /* the 32-bit task is in its TSS, whose other fields stay */
    TEST_CHECK(get(uc, OldTss + 0x20, 4) == Code + 7);
    for (int i = 0; i < 8; i++) {
        const uint32_t want = i == 4 ? Stack : 0x51510000 + 0x101 * i;

        TEST_CHECK(get(uc, OldTss + 0x28 + 4 * i, 4) == want);
        TEST_MSG("register %d of the old task: %llx", i,
                 (unsigned long long)get(uc, OldTss + 0x28 + 4 * i, 4));
    }
    for (int i = 0; i < 0x20; i += 4) {
        TEST_CHECK(get(uc, OldTss + i, 4) == 0xeeee0000 + i);
        TEST_MSG("old TSS + %x: %llx", i,
                 (unsigned long long)get(uc, OldTss + i, 4));
    }
    TEST_CHECK((get(uc, Gdt + OldTask + 5, 1) & Busy) == 0);
    TEST_CHECK((get(uc, Gdt + Task16 + 5, 1) & Busy) != 0);

    /* and back again */
    TEST_CHECK(run(uc, Start + 1, &trap) == -1);
    TEST_MSG("exception %d", (int)trap.number);
    TEST_CHECK(reg(uc, UC_X86_REG_EIP) == Code + 8);
    TEST_CHECK(task(uc) == OldTask);
    for (int i = 0; i < 8; i++) {
        TEST_CHECK(reg(uc, registers[i]) ==
                   (i == 4 ? Stack : 0x51510000u + 0x101 * i));
    }
    TEST_CHECK(reg(uc, UC_X86_REG_DS) == Data0);
    TEST_CHECK(get(uc, Tss16 + 0x0e, 2) == Start + 12);
    TEST_CHECK(get(uc, Tss16 + 0x12, 2) == 0x1234);
    TEST_CHECK(get(uc, Tss16 + 0x14, 2) == 0x1601);
    TEST_CHECK(get(uc, Tss16 + 0x22, 2) == Data3);
    TEST_CHECK(get(uc, Tss16 + 0x24, 2) == Code0);
    TEST_CHECK(get(uc, Tss16 + 0x26, 2) == Data0);
    TEST_CHECK(get(uc, Tss16 + 0x28, 2) == Data0Fresh);
    TEST_CHECK(get(uc, Tss16 + 0x2a, 2) == LdtEntry);
    for (int i = 0x2c; i < 0x40; i += 2) {
        TEST_CHECK(get(uc, Tss16 + i, 2) == 0xcc00u + i);
        TEST_MSG("behind the 16-bit TSS, at %x: %llx", i,
                 (unsigned long long)get(uc, Tss16 + i, 2));
    }
}

static void test_x86_task_16bit(void)
{
    EACH_WAY(uc, switch_to_16bit(uc));
}

/* A nested task whose link names itself returns to where it was, for it is
 * saved before it is loaded. */
static void return_to_itself(uc_engine *uc)
{
    static const uint8_t code[] = {0xcf, 0xf4}; /* iretd; hlt */
    Trap trap;

    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    put(uc, OldTss, OldTask, 2);
    put(uc, OldTss + 0x20, Start, 4);
    set(uc, UC_X86_REG_EFLAGS, Nested | 2);
    TEST_CHECK(run(uc, Code, &trap) == -1);
    TEST_CHECK(reg(uc, UC_X86_REG_EIP) == Code + 2);
    TEST_MSG("EIP %x", reg(uc, UC_X86_REG_EIP));
    TEST_CHECK(reg(uc, UC_X86_REG_ECX) == 0x51510101);
    TEST_MSG("ECX %x", reg(uc, UC_X86_REG_ECX));
}

static void test_x86_task_returns_to_itself(void)
{
    EACH_WAY(uc, return_to_itself(uc));
}

/* What is wrong with the registers of the new task is found when the switch
 * has been made: the exception is one of the new task, in front of its first
 * instruction. */
static void faults_in_new_task(uc_engine *uc, int number, uint32_t cs)
{
    const uint32_t data3 = Data3 | 3;
    Trap trap;

    put_transfer(uc, 0xea, Gate);
    TEST_CHECK(run(uc, Code, &trap) == number);
    TEST_MSG("exception %d, not %d", (int)trap.number, number);
    TEST_CHECK(trap.eip == get(uc, Tss32 + 0x20, 4));
    TEST_MSG("exception %d at %x", number, trap.eip);
    TEST_CHECK(reg(uc, UC_X86_REG_EAX) == 0x32320000);
    TEST_CHECK(reg(uc, UC_X86_REG_CS) == cs);
    TEST_CHECK(task(uc) == Task32);
    TEST_CHECK(get(uc, OldTss + 0x20, 4) == Code + 7);
    /* the breakpoints of the old task are gone, and those of all stay */
    TEST_CHECK((reg(uc, UC_X86_REG_DR7) & 0xff) == 0x08);
    TEST_MSG("DR7 %x", reg(uc, UC_X86_REG_DR7));
    /* The level is the one of the new CS: a stack segment of level 3 may be
     * loaded only there. */
    TEST_CHECK((uc_reg_write(uc, UC_X86_REG_SS, &data3) == UC_ERR_OK) ==
               ((cs & 3) == 3));
    TEST_MSG("exception %d is not one of level %u", number, cs & 3);
}

static void test_x86_task_faults(void)
{
    static const struct {
        int number;
        uint32_t offset, value; /* what is wrong in the TSS */
        uint32_t cs;
    } cases[] = {
        {10, 0x60, 4, Code0},             /* an LDT in the LDT */
        {10, 0x60, Data0, Code0},         /* not an LDT */
        {10, 0x4c, Data0, Data0},         /* no code */
        {10, 0x4c, Code3, Code3},         /* RPL is not DPL */
        {10, 0x4c, Code3 | 3, Code3 | 3}, /* the stack is of level 0 */
        {12, 0x50, Absent, Code0},        /* the stack is not present */
        {11, 0x54, Absent, Code0},        /* nor is DS */
        {13, 0x4c, Short, Short},         /* EIP is outside */
        {1, 0x64, 1, Code0},              /* the T bit */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        EACH_WAY(uc, {
            put(uc, Tss32 + cases[i].offset, cases[i].value, 4);
            set(uc, UC_X86_REG_DR7, 0x409);
            faults_in_new_task(uc, cases[i].number, cases[i].cs);
        });
    }
}

/* A task gate has to name a TSS of the GDT. */
static void local_gate(uc_engine *uc)
{
    Trap trap;

    put_transfer(uc, 0x9a, LocalGate);
    TEST_CHECK(run(uc, Code, &trap) == 13);
    TEST_MSG("exception %d", (int)trap.number);
    TEST_CHECK(trap.eip == Code && task(uc) == OldTask);
}

static void test_x86_task_local_gate(void)
{
    EACH_WAY(uc, local_gate(uc));
}

/* A conforming code segment of level 0 runs at the level of its selector. The
 * segments that a task switch loads are accessed. */
static void loads_segments(uc_engine *uc, uint32_t cs, uint32_t ss)
{
    static const uint32_t loaded[] = {Code0Fresh, Data0Fresh, Conforming};
    Trap trap;

    put(uc, Start, 0x80cdc88c, 4); /* mov eax, cs; int 0x80 */
    put(uc, Tss32 + 0x4c, cs, 4);
    put(uc, Tss32 + 0x50, ss, 4);
    put_transfer(uc, 0x9a, Task32);
    TEST_CHECK(run(uc, Code, &trap) == 0x80);
    TEST_MSG("CS %x: exception %d", cs, (int)trap.number);
    TEST_CHECK(reg(uc, UC_X86_REG_EAX) == cs);
    TEST_CHECK(reg(uc, UC_X86_REG_CS) == cs);
    TEST_CHECK((reg(uc, UC_X86_REG_EFLAGS) & Nested) != 0);
    TEST_CHECK(get(uc, Tss32, 2) == OldTask);
    for (size_t i = 0; i < sizeof(loaded) / sizeof(loaded[0]); i++) {
        const bool used = loaded[i] == (cs & ~3u) || loaded[i] == (ss & ~3u);

        TEST_CHECK((get(uc, Gdt + loaded[i] + 5, 1) & 1) == used);
        TEST_MSG("descriptor %x, CS %x", loaded[i], cs);
    }
}

static void test_x86_task_segments(void)
{
    EACH_WAY(uc, loads_segments(uc, Code0Fresh, Data0Fresh));
    EACH_WAY(uc, {
        for (int i = 0; i < 6; i++) {
            put(uc, Tss32 + 0x48 + 4 * i, Data3 | 3, 4);
        }
        loads_segments(uc, Conforming | 3, Data3 | 3);
    });
}

/* A call stores the link to the old task into the new TSS. If it cannot, it
 * has changed nothing. */
static void link_is_stored(uc_engine *uc)
{
    enum { Directory = 0xa000, Table = 0xb000 };
    Trap trap;

    put(uc, Directory, Table | 3, 4);
    for (uint32_t page = 0; page < Size; page += 0x1000) {
        put(uc, Table + page / 0x1000 * 4,
            page | (page == Tss32 / 0x1000 * 0x1000 ? 1 : 3), 4);
    }
    put(uc, Tss32 + 0x1c, Directory, 4);
    set(uc, UC_X86_REG_CR3, Directory);
    set(uc, UC_X86_REG_CR0, reg(uc, UC_X86_REG_CR0) | 0x80010000);
    put_transfer(uc, 0x9a, Task32);
    TEST_CHECK(run(uc, Code, &trap) == 14);
    TEST_MSG("exception %d", (int)trap.number);
    TEST_CHECK(trap.eip == Code && task(uc) == OldTask);
    TEST_CHECK(get(uc, OldTss + 0x20, 4) == 0x7777);
    TEST_MSG("the old task has been saved");
}

static void test_x86_task_link(void)
{
    EACH_WAY(uc, link_is_stored(uc));
}

TEST_LIST = {
    {"test_x86_task_16bit", test_x86_task_16bit},
    {"test_x86_task_returns_to_itself", test_x86_task_returns_to_itself},
    {"test_x86_task_faults", test_x86_task_faults},
    {"test_x86_task_local_gate", test_x86_task_local_gate},
    {"test_x86_task_segments", test_x86_task_segments},
    {"test_x86_task_link", test_x86_task_link},
    {NULL, NULL}};
