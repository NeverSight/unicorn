/* Modified by NeverD contributors, 2027-01-01: check an uncounted return
 * to the stop address before and after linking. */
/* Modified by NeverD contributors, 2026-12-30:
 * encode branch and arithmetic operands and reserve the call displacement. */
/* Calls, returns and jumps that lead from one page to another, and what can
 * change between two of them. */
#include "unicorn_test.h"

enum {
    Page = 0x1000,
    First = 0x100000,      /* the call at its end */
    Second = First + Page, /* where it returns to */
    Callee = 0x200000,
    Elsewhere = 0x300000,
    Small = Elsewhere + 0x800, /* one instruction */
    Another = Elsewhere + Page,
    Stack = 0x400000,
    Top = Stack + 0x8000,
    Table = 0x500000,
    PageTables = 0x600000,
    Turns = 300
};

/* The loop: CMP ECX, CallCarry; CALL; in the callee ADC EAX, x;
 * CMP ECX, BackCarry; RET; behind the call ADC EDX, y; DEC ECX; JNZ. So the
 * flags are used on the other side of each way from page to page. */
enum { CallCarry = 50, BackCarry = 100 };

/* How the callee is called, and how it returns: RBX has its address, [RSI]
 * too. */
static const struct {
    int size;
    const char *code;
} calls[] = {{5, "\xe8\0\0\0\0"}, {2, "\xff\xd3"}, {2, "\xff\x16"}},
  returns[] = {{1, "\xc3"}, {3, "\xc2\x00\x00"}, {3, "\x5f\xff\xe7"}};

enum { Calls = 3, Returns = 3 };

/* The registers have other names in 32 bits. */
static int name(bool wide, int reg)
{
    switch (wide ? 0 : reg) {
    case UC_X86_REG_RAX:
        return UC_X86_REG_EAX;
    case UC_X86_REG_RBX:
        return UC_X86_REG_EBX;
    case UC_X86_REG_RCX:
        return UC_X86_REG_ECX;
    case UC_X86_REG_RDX:
        return UC_X86_REG_EDX;
    case UC_X86_REG_RSI:
        return UC_X86_REG_ESI;
    case UC_X86_REG_RDI:
        return UC_X86_REG_EDI;
    case UC_X86_REG_RSP:
        return UC_X86_REG_ESP;
    case UC_X86_REG_RIP:
        return UC_X86_REG_EIP;
    }
    return reg;
}

static void put(uc_engine *uc, bool wide, int reg, uint64_t value)
{
    const uint32_t low = value;

    OK(uc_reg_write(uc, name(wide, reg),
                    wide ? (const void *)&value : (const void *)&low));
}

static uint64_t get(uc_engine *uc, bool wide, int reg)
{
    uint64_t value = 0;
    uint32_t low = 0;

    OK(uc_reg_read(uc, name(wide, reg), wide ? (void *)&value : (void *)&low));
    return wide ? value : low;
}

typedef struct Loop {
    uc_engine *uc;
    int call, back;
    bool wide;
    uint64_t start, end;
    unsigned told;
    uint64_t page, frame; /* what a page fault changes */
} Loop;

static void store32(uint8_t *p, uint32_t value)
{
    value = LEINT32(value);
    memcpy(p, &value, sizeof(value));
}

static void write_second(Loop *l, unsigned step)
{
    /* adc edx, STEP; dec ecx; jnz START */
    uint8_t code[] = {0x83, 0xd2, step, 0xff, 0xc9, 0x0f, 0x85, 0, 0, 0, 0};
    const int32_t back = l->start - (Second + sizeof(code));

    store32(code + 7, back);
    OK(uc_mem_write(l->uc, Second, code, sizeof(code)));
    l->end = Second + sizeof(code);
}

static void write_callee(Loop *l, unsigned step)
{
    /* adc eax, STEP; cmp ecx, BackCarry */
    const uint8_t code[] = {0x83, 0xd0, step, 0x83, 0xf9, BackCarry};

    OK(uc_mem_write(l->uc, Callee, code, sizeof(code)));
    OK(uc_mem_write(l->uc, Callee + sizeof(code), returns[l->back].code,
                    returns[l->back].size));
}

static void open_loop(Loop *l, bool wide, int call, int back)
{
    const uint8_t compare[] = {0x83, 0xf9, CallCarry}; /* cmp ecx, x */
    const uint64_t callee = LEINT64(Callee);
    const uint32_t away = LEINT32(Callee - Second);
    const uint64_t at = Second - calls[call].size;

    memset(l, 0, sizeof(*l));
    l->wide = wide;
    l->call = call;
    l->back = back;
    l->start = at - sizeof(compare);
    OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &l->uc));
    OK(uc_mem_map(l->uc, First, Page, UC_PROT_ALL));
    OK(uc_mem_map(l->uc, Second, Page, UC_PROT_ALL));
    OK(uc_mem_map(l->uc, Callee, Page, UC_PROT_ALL));
    OK(uc_mem_map(l->uc, Stack, 0x10000, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(l->uc, Table, Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(l->uc, Table, &callee, 8));
    OK(uc_mem_write(l->uc, l->start, compare, sizeof(compare)));
    OK(uc_mem_write(l->uc, at, calls[call].code, calls[call].size));
    if (!call) {
        OK(uc_mem_write(l->uc, at + 1, &away, 4));
    }
    write_second(l, 1);
    write_callee(l, 3);
}

static uc_err run(Loop *l, uint32_t turns, uint64_t until, uint64_t timeout,
                  size_t count)
{
    put(l->uc, l->wide, UC_X86_REG_RAX, 0);
    put(l->uc, l->wide, UC_X86_REG_RDX, 0);
    put(l->uc, l->wide, UC_X86_REG_RCX, turns);
    put(l->uc, l->wide, UC_X86_REG_RBX, Callee);
    put(l->uc, l->wide, UC_X86_REG_RSI, Table);
    put(l->uc, l->wide, UC_X86_REG_RSP, Top);
    return uc_emu_start(l->uc, l->start, until, timeout, count);
}

static uint64_t reg(Loop *l, int id)
{
    return get(l->uc, l->wide, id);
}

/* What TURNS turns add, the first one with ECX, each STEP and the carry of a
 * comparison of ECX with LIMIT */
static uint32_t sum(uint32_t ecx, uint32_t turns, uint32_t step, uint32_t limit)
{
    uint32_t result = 0;

    for (; turns; turns--, ecx--) {
        result += step + (ecx < limit);
    }
    return result;
}

static uint32_t in_calls(uint32_t turns, uint32_t step)
{
    return sum(turns, turns, step, CallCarry);
}

static uint32_t behind_calls(uint32_t turns, uint32_t step)
{
    return sum(turns, turns, step, BackCarry);
}

/* The registers behind a run that ends at PC, with PUSHED words on the
 * stack */
static void check(Loop *l, uint64_t pc, uint32_t rax, uint32_t rdx, int pushed)
{
    const int slot = l->wide ? 8 : 4;
    const uint64_t rip = reg(l, UC_X86_REG_RIP), rsp = reg(l, UC_X86_REG_RSP);

    TEST_CHECK(rip == pc && reg(l, UC_X86_REG_RAX) == rax &&
               reg(l, UC_X86_REG_RDX) == rdx && rsp == Top - pushed * slot);
    TEST_MSG("%d bits, call %d, return %d: at %x, not %x, eax %u, not %u, edx "
             "%u, not %u, esp %x",
             l->wide ? 64 : 32, l->call, l->back, (unsigned)rip, (unsigned)pc,
             (unsigned)reg(l, UC_X86_REG_RAX), rax,
             (unsigned)reg(l, UC_X86_REG_RDX), rdx, (unsigned)rsp);
}

static void on_code(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    ((Loop *)user_data)->told++;
}

static uint64_t on_device_read(uc_engine *uc, uint64_t offset, unsigned size,
                               void *user_data)
{
    return 0;
}

static void on_device_write(uc_engine *uc, uint64_t offset, unsigned size,
                            uint64_t value, void *user_data)
{
}

enum {
    Nothing,
    SecondWritten,
    CalleeWritten,
    SecondUnmapped,
    SecondNotExecutable,
    CalleeUnmapped,
    SecondMappedAgain,
    CalleeWrites,
    CodeHook,
    BlockHook,
    EndsAtSecond,
    EndsAtCallee,
    Counted,
    Device,
    Flushes,
    Timer,
    Paging,
    PagesChanged,
    PagesChangedByFaults,
    Changes
};

/* Page tables that leave everything at its place but the page behind the
 * call: that one is at Elsewhere, where the loop adds 2. */
static void turn_paging_on(Loop *l)
{
    const int entry = l->wide ? 8 : 4;
    const int entries = Page / entry;
    const int levels = l->wide ? 4 : 2;
    uint64_t table = PageTables, first = PageTables + levels * Page, value;
    uint8_t code[64];
    int i;

    OK(uc_mem_map(l->uc, PageTables, 16 * Page, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(l->uc, Elsewhere, Page, UC_PROT_ALL));
    OK(uc_mem_read(l->uc, Second, code, l->end - Second));
    code[2] = 2;
    OK(uc_mem_write(l->uc, Elsewhere, code, l->end - Second));
    /* the upper levels: one table each, and the last of them has eight */
    for (i = 0; i < levels - 2; i++, table += Page) {
        value = LEINT64((table + Page) | 7);
        OK(uc_mem_write(l->uc, table, &value, entry));
    }
    for (i = 0; i < 8; i++) {
        value = LEINT64((first + i * Page) | 7);
        OK(uc_mem_write(l->uc, table + i * entry, &value, entry));
    }
    for (i = 0; i < 8 * entries && i * Page < PageTables + 16 * Page; i++) {
        value = i * Page;
        value = LEINT64((value == Second ? Elsewhere : value) | 7);
        OK(uc_mem_write(l->uc, first + i * entry, &value, entry));
    }
    if (l->wide) {
        put(l->uc, true, UC_X86_REG_CR4, 1 << 5); /* PAE */
    }
    put(l->uc, l->wide, UC_X86_REG_CR3, PageTables);
    put(l->uc, l->wide, UC_X86_REG_CR0,
        get(l->uc, l->wide, UC_X86_REG_CR0) | 1u << 31);
}

/* The page tables say that FRAME is at PAGE, and nobody has told the CPU. */
static void set_entry(Loop *l, uint64_t page, uint64_t frame, int flags)
{
    const int entry = l->wide ? 8 : 4;
    const uint64_t entries = PageTables + (l->wide ? 4 : 2) * Page;
    const uint64_t value = LEINT64(frame | flags);

    OK(uc_mem_write(l->uc, entries + page / Page * entry, &value, entry));
}

/* A handler of page faults that copies a page when it is written. */
static void on_fault(uc_engine *uc, uint32_t number, void *user_data)
{
    Loop *l = user_data;

    TEST_CHECK(number == 14 && get(uc, l->wide, UC_X86_REG_CR2) == l->page);
    set_entry(l, l->page, l->frame, 7);
    l->told++;
    OK(uc_emu_stop(uc));
}

/* The program puts FRAME at PAGE, with INVLPG or by a page fault. */
static void change_page(Loop *l, int change, uint64_t page, uint64_t frame)
{
    const bool faults = change == PagesChangedByFaults;
    /* mov [rdi], ecx, or invlpg [rdi] */
    const char *code = faults ? "\x89\x0f\x90" : "\x0f\x01\x3f";

    OK(uc_mem_write(l->uc, Small, code, 3));
    if (!faults) {
        set_entry(l, page, frame, 7);
    }
    l->page = page;
    l->frame = frame;
    l->told = 0;
    put(l->uc, l->wide, UC_X86_REG_RDI, page);
    OK(uc_emu_start(l->uc, Small, Small + 3, 0, 0));
    TEST_CHECK(l->told == faults);
}

/* How often a page can be linked again behind a flush of the TLB is limited:
 * more flushes than that */
enum { ManyFlushes = 100 };

static void change_and_run(Loop *l, int change)
{
    static const uint8_t writes[] = {0x83, 0xd0, 3,    0x83, 0xf9, BackCarry,
                                     0x75, 3,    0xc6, 0x07, 9};
    const uint32_t eax = in_calls(Turns, 3), edx = behind_calls(Turns, 1);
    const int in_turn = 2 + 2 + (l->back == 2 ? 2 : 1) + 3;
    uint8_t code[16];
    uc_hook hook;
    int i;

    switch (change) {
    case Nothing:
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, edx, 0);
        break;
    case SecondWritten:
        write_second(l, 2);
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, behind_calls(Turns, 2), 0);
        break;
    case CalleeWritten:
        write_callee(l, 5);
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, in_calls(Turns, 5), edx, 0);
        break;
    case SecondUnmapped:
        OK(uc_mem_unmap(l->uc, Second, Page));
        uc_assert_err(UC_ERR_FETCH_UNMAPPED, run(l, Turns, l->end, 0, 0));
        check(l, Second, 3, 0, 0);
        break;
    case SecondNotExecutable:
        OK(uc_mem_protect(l->uc, Second, Page, UC_PROT_READ));
        uc_assert_err(UC_ERR_FETCH_PROT, run(l, Turns, l->end, 0, 0));
        check(l, Second, 3, 0, 0);
        break;
    case CalleeUnmapped:
        OK(uc_mem_unmap(l->uc, Callee, Page));
        uc_assert_err(UC_ERR_FETCH_UNMAPPED, run(l, Turns, l->end, 0, 0));
        check(l, Callee, 0, 0, 1);
        break;
    case SecondMappedAgain:
        OK(uc_mem_unmap(l->uc, Second, Page));
        OK(uc_mem_map(l->uc, Second, Page, UC_PROT_ALL));
        write_second(l, 7);
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, behind_calls(Turns, 7), 0);
        break;
    case CalleeWrites:
        /* adc eax, 3; cmp ecx, 100; jne 1f; mov byte ptr [rdi], 9; 1: */
        if (l->back == 2) {
            break; /* it takes RDI for the return address */
        }
        OK(uc_mem_write(l->uc, Callee, writes, sizeof(writes)));
        OK(uc_mem_write(l->uc, Callee + sizeof(writes), returns[l->back].code,
                        returns[l->back].size));
        put(l->uc, l->wide, UC_X86_REG_RDI, Second + 2);
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax,
              sum(Turns, Turns - BackCarry, 1, BackCarry) +
                  behind_calls(BackCarry, 9),
              0);
        break;
    case CodeHook:
        OK(uc_hook_add(l->uc, &hook, UC_HOOK_CODE, on_code, l, 1, 0));
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, edx, 0);
        TEST_CHECK(l->told == Turns * in_turn);
        break;
    case BlockHook:
        OK(uc_hook_add(l->uc, &hook, UC_HOOK_BLOCK, on_code, l, 1, 0));
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, edx, 0);
        TEST_CHECK(l->told == Turns * 3);
        break;
    case EndsAtSecond:
        OK(run(l, Turns, Second, 0, 0));
        check(l, Second, 3, 0, 0);
        break;
    case EndsAtCallee:
        OK(run(l, Turns, Callee, 0, 0));
        check(l, Callee, 0, 0, 1);
        break;
    case Counted:
        /* 100 turns, and up to the callee */
        OK(run(l, Turns, l->end, 0, 100 * in_turn + 2));
        check(l, Callee, 300, 100, 1);
        break;
    case Device:
        OK(uc_mmio_map(l->uc, Elsewhere, Page, on_device_read, NULL,
                       on_device_write, NULL));
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, edx, 0);
        break;
    case Flushes:
        for (i = 0; i < ManyFlushes; i++) {
            OK(uc_ctl_flush_tlb(l->uc));
            OK(run(l, 100, l->end, 0, 0));
            check(l, l->end, in_calls(100, 3), behind_calls(100, 1), 0);
        }
        break;
    case Timer:
        /* for ever, but for the timer */
        OK(run(l, 0, 0, 10000, 0));
        {
            const uint64_t pc = reg(l, UC_X86_REG_RIP);
            const uint32_t turns = 0 - (uint32_t)reg(l, UC_X86_REG_RCX);
            const bool returned = pc == Second + 3; /* behind the ADC */
            const bool called =
                returned || pc == Second || (pc > Callee && pc < Callee + Page);

            TEST_CHECK(turns > 0);
            TEST_CHECK((uint32_t)reg(l, UC_X86_REG_RDX) ==
                       sum(0, turns + returned, 1, BackCarry));
            TEST_CHECK((uint32_t)reg(l, UC_X86_REG_RAX) ==
                       sum(0, turns + called, 3, CallCarry));
        }
        break;
    case Paging:
        turn_paging_on(l);
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, behind_calls(Turns, 2), 0);
        put(l->uc, l->wide, UC_X86_REG_CR0,
            get(l->uc, l->wide, UC_X86_REG_CR0) & ~(1u << 31));
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, edx, 0);
        break;
    case PagesChanged:
    case PagesChangedByFaults:
        turn_paging_on(l);
        OK(uc_mem_map(l->uc, Another, Page, UC_PROT_ALL));
        OK(uc_mem_read(l->uc, Callee, code, sizeof(code)));
        code[2] = 5;
        OK(uc_mem_write(l->uc, Another, code, sizeof(code)));
        if (change == PagesChangedByFaults) {
            /* read-only, also for the system */
            set_entry(l, Second, Elsewhere, 5);
            set_entry(l, Callee, Callee, 5);
            put(l->uc, l->wide, UC_X86_REG_CR0,
                get(l->uc, l->wide, UC_X86_REG_CR0) | 1u << 16);
            OK(uc_hook_add(l->uc, &hook, UC_HOOK_INTR, (void *)on_fault, l, 1,
                           0));
        }
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, behind_calls(Turns, 2), 0);
        change_page(l, change, Second, Second);
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, eax, edx, 0);
        change_page(l, change, Callee, Another);
        OK(run(l, Turns, l->end, 0, 0));
        check(l, l->end, in_calls(Turns, 5), edx, 0);
        break;
    }
}

/* With neither hooks nor an instruction count, the first RET asks for a
 * link. It must reach the stop address even before a link can be installed. */
static void test_return_to_until(void)
{
    for (int wide = 0; wide < 2; wide++) {
        Loop l;

        open_loop(&l, wide, 0, 0);
        OK(run(&l, 1, Second, UC_SECOND_SCALE, 0));
        check(&l, Second, in_calls(1, 3), 0, 0);
        OK(run(&l, 1, l.end, 0, 0));
        check(&l, l.end, in_calls(1, 3), behind_calls(1, 1), 0);
        OK(run(&l, 1, Second, UC_SECOND_SCALE, 0));
        check(&l, Second, in_calls(1, 3), 0, 0);
        OK(uc_close(l.uc));
    }
}

/* Where a run ended, the next one goes on: what led to the end the first time
 * must lead on then. */
static void test_ends_first(void)
{
    static const uint64_t ends[] = {Second, Callee, Second + 3, Callee + 3};
    int call, back, wide;
    size_t i;

    for (wide = 0; wide < 2; wide++) {
        for (call = 0; call < Calls; call++) {
            for (back = 0; back < Returns; back++) {
                for (i = 0; i < 4 * 4; i++) {
                    Loop l;
                    int n;

                    TEST_CASE_("ends %d", (int)i);
                    open_loop(&l, wide, call, back);
                    for (n = 0; n < 3; n++) {
                        OK(run(&l, Turns, ends[n & 1 ? i / 4 : i % 4], 0, 0));
                    }
                    for (n = 0; n < 2; n++) {
                        OK(run(&l, Turns, l.end, 0, 0));
                        check(&l, l.end, in_calls(Turns, 3),
                              behind_calls(Turns, 1), 0);
                    }
                    OK(uc_close(l.uc));
                }
            }
        }
    }
}

static void test_changes_between_runs(void)
{
    int call, back, change, wide;

    for (wide = 0; wide < 2; wide++) {
        for (call = 0; call < Calls; call++) {
            for (back = 0; back < Returns; back++) {
                for (change = 0; change < Changes; change++) {
                    Loop l;

                    TEST_CASE_("change %d", change);
                    open_loop(&l, wide, call, back);
                    /* the second run finds all links */
                    OK(run(&l, Turns, l.end, 0, 0));
                    OK(run(&l, Turns, l.end, 0, 0));
                    check(&l, l.end, in_calls(Turns, 3), behind_calls(Turns, 1),
                          0);
                    change_and_run(&l, change);
                    OK(uc_close(l.uc));
                }
            }
        }
    }
}

/* Functions on many pages that call each other, some of them across the end
 * of a page. A model says what they compute. */
enum { Functions = 14, Room = 0x40, MainCode = 0x700000, Area = 0x600000 };
enum { Pages = 6, Behind = 77 };

typedef struct Function {
    uint64_t at;
    uint32_t add;
    int rotate;
    int calls[2]; /* functions behind this one, or -1 */
    int tail;     /* a jump to one of them in place of the return, or -1 */
    int by;       /* how it calls and returns */
} Function;

typedef struct Program {
    uc_engine *uc;
    bool wide;
    Function f[Functions];
    unsigned told;
} Program;

static uint32_t random_state;

static unsigned pick(unsigned n)
{
    random_state = random_state * 1664525 + 1013904223;
    return (random_state >> 8) % n;
}

static uint32_t compute(const Program *p, int i, uint32_t x)
{
    const Function *f = &p->f[i];
    int n;

    x += f->add;
    for (n = 0; n < 2; n++) {
        if (f->calls[n] >= 0) {
            x = compute(p, f->calls[n], x);
            x += Behind + (x & 1); /* what ROL leaves in CF */
        }
    }
    x = x << f->rotate | x >> (32 - f->rotate);
    return f->tail >= 0 ? compute(p, f->tail, x) : x;
}

static void write_function(Program *p, int i)
{
    const Function *f = &p->f[i];
    uint8_t code[Room];
    int size = 0, n;

    code[size++] = 0x05; /* add eax, imm32 */
    store32(code + size, f->add);
    size += 4;
    for (n = 0; n < 3; n++) {
        const int to = n < 2 ? f->calls[n] : f->tail;
        uint32_t target;

        if (n == 2) {
            code[size++] = 0xc1; /* rol eax, imm8 */
            code[size++] = 0xc0;
            code[size++] = f->rotate;
        }
        if (to < 0) {
            continue;
        }
        target = p->f[to].at;
        if (f->by & 1 << n) {
            code[size++] = 0xbb; /* mov ebx, target; call or jmp rbx */
            store32(code + size, target);
            size += 4;
            code[size++] = 0xff;
            code[size++] = n == 2 ? 0xe3 : 0xd3;
        } else {
            target -= f->at + size + 5;
            code[size++] = n == 2 ? 0xe9 : 0xe8;
            store32(code + size, target);
            size += 4;
        }
        if (n < 2) {
            code[size++] = 0x83; /* adc eax, imm8 */
            code[size++] = 0xd0;
            code[size++] = Behind;
        }
    }
    if (f->tail < 0) {
        const int back = f->by >> 3 & 3;

        n = back == 3 ? 0 : back;
        memcpy(code + size, returns[n].code, returns[n].size);
        size += returns[n].size;
    }
    TEST_CHECK(size <= Room);
    OK(uc_mem_write(p->uc, f->at, code, size));
}

static void make_program(Program *p, bool wide)
{
    /* 1: call f0; dec ecx; jnz 1b */
    uint8_t code[] = {0xe8, 0, 0, 0, 0, 0xff, 0xc9, 0x75, 0xf7};
    int32_t away;
    int i, n;

    memset(p, 0, sizeof(*p));
    p->wide = wide;
    OK(uc_open(UC_ARCH_X86, wide ? UC_MODE_64 : UC_MODE_32, &p->uc));
    OK(uc_mem_map(p->uc, Area, (Pages + 1) * Page, UC_PROT_ALL));
    OK(uc_mem_map(p->uc, MainCode, Page, UC_PROT_ALL));
    OK(uc_mem_map(p->uc, Stack, 0x10000, UC_PROT_READ | UC_PROT_WRITE));
    for (i = 0; i < Functions; i++) {
        Function *f = &p->f[i];
        bool free;

        do {
            f->at = Area + pick(Pages) * Page +
                    (pick(3) ? pick(Page / Room) * Room : Page - pick(24));
            free = true;
            for (n = 0; n < i; n++) {
                free &=
                    f->at >= p->f[n].at + Room || p->f[n].at >= f->at + Room;
            }
        } while (!free);
        f->add = pick(~0u);
        f->rotate = 1 + pick(31);
        f->by = pick(32);
        for (n = 0; n < 2; n++) {
            f->calls[n] = i + 1 < Functions && pick(3) ? i + 1 + pick(3) : -1;
            if (f->calls[n] >= Functions) {
                f->calls[n] = -1;
            }
        }
        f->tail = i + 1 < Functions && !pick(4) ? i + 1 : -1;
    }
    for (i = 0; i < Functions; i++) {
        write_function(p, i);
    }
    away = p->f[0].at - (MainCode + 5);
    store32(code + 1, away);
    OK(uc_mem_write(p->uc, MainCode, code, sizeof(code)));
}

static void on_any(uc_engine *uc, uint64_t address, uint32_t size,
                   void *user_data)
{
    ((Program *)user_data)->told++;
}

static void change_program(Program *p)
{
    const int i = pick(Functions);
    const uint64_t page = Area + pick(Pages) * Page;
    uint8_t copy[Page];

    switch (pick(8)) {
    case 0:
        OK(uc_ctl_flush_tlb(p->uc));
        break;
    case 1:
        p->f[i].add = pick(~0u);
        write_function(p, i);
        break;
    case 2:
        p->f[i].rotate = 1 + pick(31);
        write_function(p, i);
        break;
    case 3: /* the same code in other memory */
        OK(uc_mem_read(p->uc, page, copy, Page));
        OK(uc_mem_unmap(p->uc, page, Page));
        OK(uc_mem_map(p->uc, page, Page, UC_PROT_ALL));
        OK(uc_mem_write(p->uc, page, copy, Page));
        break;
    case 4:
        OK(uc_ctl_remove_cache(p->uc, page, page + Page));
        break;
    case 5:
        OK(uc_ctl_flush_tb(p->uc));
        break;
    default:
        break;
    }
}

static void test_random_functions(void)
{
    int program, r;

    random_state = 1228;
    for (program = 0; program < 60; program++) {
        Program p;

        TEST_CASE_("program %d", program);
        make_program(&p, program % 2);
        for (r = 0; r < 30; r++) {
            const uint32_t turns = 70 + pick(100);
            const bool hooked = !pick(6);
            const uint32_t rax = pick(~0u);
            uint32_t right = rax, i;
            uint64_t result;
            uc_hook hook;

            for (i = 0; i < turns; i++) {
                right = compute(&p, 0, right);
            }
            if (hooked) {
                OK(uc_hook_add(p.uc, &hook,
                               pick(2) ? UC_HOOK_CODE : UC_HOOK_BLOCK, on_any,
                               &p, 1, 0));
            }
            p.told = 0;
            put(p.uc, p.wide, UC_X86_REG_RAX, rax);
            put(p.uc, p.wide, UC_X86_REG_RCX, turns);
            put(p.uc, p.wide, UC_X86_REG_RSP, Top);
            OK(uc_emu_start(p.uc, MainCode, MainCode + 9, 0,
                            pick(5) ? 0 : 10000000));
            result = get(p.uc, p.wide, UC_X86_REG_RAX);
            TEST_CHECK(result == right &&
                       get(p.uc, p.wide, UC_X86_REG_RCX) == 0 &&
                       get(p.uc, p.wide, UC_X86_REG_RSP) == Top);
            TEST_MSG("run %d: %x, not %x, %u turns left", r, (unsigned)result,
                     right, (unsigned)get(p.uc, p.wide, UC_X86_REG_RCX));
            TEST_CHECK(!hooked || p.told >= 3 * turns);
            if (hooked) {
                OK(uc_hook_del(p.uc, hook));
            }
            change_program(&p);
        }
        OK(uc_close(p.uc));
    }
}

TEST_LIST = {{"test_changes_between_runs", test_changes_between_runs},
             {"test_return_to_until", test_return_to_until},
             {"test_ends_first", test_ends_first},
             {"test_random_functions", test_random_functions},
             {NULL, NULL}};
