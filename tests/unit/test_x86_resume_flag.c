/* Original tests of the resume flag, NeverD contributors, 2026-12-25. Licensed
 * under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2027-01-01: register and guest values. */
#include "test_guest_values.h"

/* EFLAGS.RF holds for one instruction: it is clear behind it, however the run
 * goes on there. */
enum { Code = 0x10000, Data = 0x20000, Size = 0x1000, Resume = 0x10000 };

struct program {
    const char *name;
    unsigned first; /* the size of the first instruction */
    unsigned size;
    const char *code;
};

#define CODE(first, bytes) first, sizeof(bytes) - 1, bytes

static const struct program programs[] = {
    {"nop; nop", CODE(1, "\x90\x90")},
    {"add [rsi], ebx; nop", CODE(2, "\1\x1e\x90")},
    {"mov ebx, [rsi]; nop", CODE(2, "\x8b\x1e\x90")},
    {"cpuid; nop", CODE(2, "\x0f\xa2\x90")},
    {"jmp +0; nop", CODE(2, "\xeb\0\x90")},
    {"pause; nop", CODE(2, "\xf3\x90\x90")},
    {"fldcw [rsi]; nop", CODE(2, "\xd9\x2e\x90")},
};

enum { Runs, Hooked, Stopped, Steps, Ways };

static const char *const ways[] = {"one run", "a code hook", "a stop behind it",
                                   "steps"};

static unsigned stop_at;

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    uint32_t *flags = user_data;

    if (at == Code + stop_at) {
        OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, flags));
    }
}

static void on_stop(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    if (at == Code + stop_at) {
        OK(uc_emu_stop(uc));
    }
}

static void on_access(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                      int64_t value, void *user_data)
{
}

static void test_x86_resume_flag_ends(void)
{
    const size_t count = sizeof(programs) / sizeof(programs[0]);

    for (size_t i = 0; i < count * Ways * 2; i++) {
        const struct program *p = &programs[i / (Ways * 2)];
        const unsigned way = i / 2 % Ways;
        const bool watched = i % 2;
        const uint64_t data = Data;
        const uint32_t set = 0x202 | Resume;
        uint32_t flags = 0, seen = 0;
        uint64_t pc = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, p->code, p->size));
        OK(uc_reg_write(uc, UC_X86_REG_RSI, &data));
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &set));
        OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
        TEST_CHECK(flags & Resume);
        if (watched) {
            OK(uc_hook_add(uc, &hook,
                           UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE |
                               UC_HOOK_MEM_READ_AFTER | UC_HOOK_MEM_WRITE_AFTER,
                           on_access, NULL, 1, 0));
        }
        stop_at = p->first;
        if (way == Hooked) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_code, &seen, 1, 0));
        } else if (way == Stopped) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_stop, NULL, 1, 0));
        }
        OK(uc_emu_start(uc, Code, Code + p->size, 0, way == Steps));
        OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
        OK(uc_reg_read(uc, UC_X86_REG_RIP, &pc));
        TEST_CHECK(
            !(flags & Resume) && !(seen & Resume) &&
            pc == Code + (way == Stopped || way == Steps ? p->first : p->size));
        TEST_MSG("%s, %s%s: RIP +%x with flags %x, the hook sees %x", p->name,
                 ways[way], watched ? ", memory hooks" : "",
                 (unsigned)(pc - Code), (unsigned)flags, (unsigned)seen);
        OK(uc_close(uc));
    }
}

/*
 * An instruction that loads EFLAGS with RF set holds the breakpoint at its
 * target back: IRET with a 32-bit operand and a switch to another task. The
 * expectations are what KVM does on a processor.
 */
enum { At = 0x3000, Target = 0x4000, Stack = 0x2000, Gdt = 0x500 };
enum { OldTask = 0x600, NewTask = 0x700 };
enum { RealIretd, RealIret, Iretd, IretdVm86, FarJump, TaskJump, TaskCall };

static const struct {
    const char *name;
    unsigned size;
    const char *code;
    bool loads; /* takes RF from the image */
} loads[] = {
    {"real mode, iretd", 2, "\x66\xcf", true},
    {"real mode, iret", 1, "\xcf", false},
    {"iretd", 1, "\xcf", true},
    {"iretd to virtual-8086 mode", 1, "\xcf", true},
    {"far jump", 7, "\xea\x00\x40\0\0\x08\0", false},
    {"far jump to a task", 7, "\xea\0\0\0\0\x28\0", true},
    {"far call of a task", 7, "\x9a\0\0\0\0\x28\0", true},
};

static uint64_t descriptor(uint32_t base, uint32_t limit, unsigned access,
                           unsigned flags)
{
    return (limit & 0xffff) | (uint64_t)base << 16 | (uint64_t)access << 40 |
           (uint64_t)(limit >> 16) << 48 | (uint64_t)flags << 52;
}

static uc_engine *open_loader(unsigned kind, unsigned lead, uint32_t image)
{
    static const uint8_t nops[] = {0x90, 0x90, 0x90, 0x90};
    const bool real = kind == RealIretd || kind == RealIret;
    const uint32_t flags = 2 | Resume, sp = Stack;
    uint32_t frame[9] = {Target, real || kind == IretdVm86 ? 0 : 8, image,
                         0x6000};
    const uint16_t frame16[3] = {Target, 0, (uint16_t)image};
    uc_engine *uc;

    OK(uc_open(UC_ARCH_X86, real ? UC_MODE_16 : UC_MODE_32, &uc));
    OK(uc_mem_map(uc, 0, 0x10000, UC_PROT_ALL));
    OK(uc_mem_write(uc, At, nops, lead));
    OK(uc_mem_write(uc, At + lead, loads[kind].code, loads[kind].size));
    OK(uc_mem_write(uc, Target, nops, sizeof(nops)));
    if (kind == RealIret) {
        guest_write_le_halfwords(uc, Stack, frame16,
                                 sizeof(frame16) / sizeof(frame16[0]));
    } else {
        guest_write_le_words(uc, Stack, frame,
                             sizeof(frame) / sizeof(frame[0]));
    }
    if (!real) {
        const uint64_t gdt[6] = {0,
                                 descriptor(0, 0xfffff, 0x9b, 0xc),
                                 descriptor(0, 0xfffff, 0x93, 0xc),
                                 0,
                                 descriptor(OldTask, 0x67, 0x8b, 0),
                                 descriptor(NewTask, 0x67, 0x89, 0)};
        const uc_x86_mmr gdtr = {0, Gdt, sizeof(gdt) - 1, 0};
        const uc_x86_mmr tr = {0x20, OldTask, 0x67, 0x8b00};
        const int segment[] = {UC_X86_REG_SS, UC_X86_REG_DS, UC_X86_REG_ES,
                               UC_X86_REG_FS, UC_X86_REG_GS};
        const uint16_t code = 8, data = 0x10;
        uint32_t task[26] = {0};

        task[8] = Target;
        task[9] = image;
        task[14] = 0x6000;
        for (unsigned i = 18; i < 24; i++) {
            task[i] = i == 19 ? code : data;
        }
        for (size_t i = 0; i < sizeof(gdt) / sizeof(gdt[0]); i++) {
            guest_write_le64(uc, Gdt + i * sizeof(gdt[0]), gdt[i]);
        }
        guest_write_le_words(uc, NewTask, task, sizeof(task) / sizeof(task[0]));
        OK(uc_reg_write(uc, UC_X86_REG_GDTR, &gdtr));
        OK(uc_reg_write(uc, UC_X86_REG_TR, &tr));
        OK(uc_reg_write(uc, UC_X86_REG_CS, &code));
        for (unsigned i = 0; i < 5; i++) {
            OK(uc_reg_write(uc, segment[i], &data));
        }
    }
    OK(uc_reg_write(uc, UC_X86_REG_ESP, &sp));
    OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
    return uc;
}

static void on_nothing(uc_engine *uc, uint64_t at, uint32_t size,
                       void *user_data)
{
}

static void on_exception(uc_engine *uc, uint32_t number, void *user_data)
{
    *(uint32_t *)user_data = number;
    OK(uc_emu_stop(uc));
}

static void test_x86_resume_flag_loaded(void)
{
    enum { Ended, Counted, Single, Watched, Kinds = 7 };

    for (unsigned i = 0; i < Kinds * 2 * 2 * 4; i++) {
        const unsigned kind = i / 16, lead = i / 8 % 2 * 2, way = i % 4;
        const bool set = i / 4 % 2, held = set && loads[kind].loads;
        const uint32_t image =
            2 | (set ? Resume : 0) | (kind == IretdVm86 ? 0x20000 : 0);
        const uint32_t armed = 0x402, target = Target;
        uint32_t flags = 0, next = 0, number = 0;
        uc_engine *uc = open_loader(kind, lead, image);
        uc_hook hook;

        if (way == Watched) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_nothing, NULL, 1, 0));
        }
        if (way == Counted) {
            OK(uc_emu_start(uc, At, 0, 0, lead + 1));
        } else if (way == Single) {
            for (unsigned n = 0; n <= lead; n++) {
                OK(uc_emu_start(uc, At + n, 0, 0, 1));
            }
        } else {
            OK(uc_emu_start(uc, At, Target, 0, 0));
        }
        OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags));
        OK(uc_emu_start(uc, Target, Target + 1, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &next));
        TEST_CHECK(!(flags & Resume) == !held && !(next & Resume));
        TEST_MSG("%s behind %u others, image %x, way %u: flags %x, one "
                 "instruction later %x",
                 loads[kind].name, lead, image, way, flags, next);
        OK(uc_close(uc));

        /* And the breakpoint that it is for. */
        uc = open_loader(kind, lead, image);
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_exception, &number, 1, 0));
        OK(uc_reg_write(uc, UC_X86_REG_DR0, &target));
        OK(uc_reg_write(uc, UC_X86_REG_DR7, &armed));
        OK(uc_emu_start(uc, At, Target + 1, 0, 0));
        TEST_CHECK(number == !held);
        TEST_MSG("%s behind %u others, image %x: exception %u",
                 loads[kind].name, lead, image, number);
        OK(uc_close(uc));
    }
}

/*
 * What an instruction leaves at its end, and what a trap or a fault finds
 * between two elements of a string: the exception that comes, its EIP, and RF
 * and DR6 then. The expectations are what a processor does under KVM.
 */
enum { Trap = 0x100, Overflow = 0x800, None = 0xff, Step = 0x4000 };

static const struct ending {
    const char *name;
    unsigned first; /* not used */
    unsigned size;
    const char *code;
    uint32_t flags;
    unsigned breakpoint; /* the offset of one, or None */
    int number;          /* -1: the program comes to its HLT */
    unsigned at;
    bool resume;     /* RF is set by then */
    uint32_t status; /* DR6: the breakpoint, the single step */
    uint32_t left;   /* ECX, which is 3 at the start */
} endings[] = {
    {"int 31", CODE(2, "\xcd\x1f"), Resume, None, 31, 2, false, 0, 3},
    {"int3", CODE(1, "\xcc"), Resume, None, 3, 1, false, 0, 3},
    {"into", CODE(1, "\xce"), Resume | Overflow, None, 4, 1, false, 0, 3},
    {"int 1", CODE(2, "\xcd\1"), Resume, None, 1, 2, false, 0, 3},
    {"int1", CODE(1, "\xf1"), Resume, None, 1, 1, false, 0, 3},
    {"hlt", CODE(1, "\xf4"), Resume, None, -1, 1, false, 0, 3},
    {"pause", CODE(2, "\xf3\x90\x90\xf4"), Resume, None, -1, 4, false, 0, 3},
    {"pause, a step", CODE(2, "\xf3\x90\x90\xf4"), Trap, None, 1, 2, false,
     Step, 3},
    {"pause behind a load of SS, a step", CODE(2, "\x8e\xd0\xf3\x90\x90\xf4"),
     Trap, None, 1, 4, false, Step, 3},
    {"nop, a breakpoint behind it", CODE(1, "\x90\x90\xf4"), Resume, 1, 1, 1,
     false, 1, 3},
    {"two nops, a breakpoint behind them", CODE(1, "\x90\x90\xf4"), Resume, 2,
     1, 2, false, 1, 3},
    {"nop, a breakpoint at it", CODE(1, "\x90\x90\xf4"), Resume, 0, -1, 3,
     false, 0, 3},
    {"pause, a breakpoint behind it", CODE(2, "\xf3\x90\x90\xf4"), Resume, 2, 1,
     2, false, 1, 3},
    {"fldcw, a breakpoint behind it", CODE(3, "\xd9\x6e\x40\x90\xf4"), Resume,
     3, 1, 3, false, 1, 3},
    {"rep movsb, a breakpoint behind it", CODE(2, "\xf3\xa4\x90\xf4"), Resume,
     2, 1, 2, false, 1, 0},
    {"rep movsb, a breakpoint at it", CODE(2, "\xf3\xa4\x90\xf4"), Resume, 0,
     -1, 4, false, 0, 0},
    {"rep lodsb, a breakpoint at it", CODE(2, "\xf3\xac\x90\xf4"), Resume, 0,
     -1, 4, false, 0, 0},
    {"repe scasb, a breakpoint at it", CODE(2, "\xf3\xae\x90\xf4"), Resume, 0,
     -1, 4, false, 0, 0},
    {"rep outsb, a breakpoint at it", CODE(2, "\xf3\x6e\x90\xf4"), Resume, 0,
     -1, 4, false, 0, 0},
    {"rep movsb, a step", CODE(2, "\xf3\xa4\x90\xf4"), Trap, None, 1, 0, true,
     Step, 2},
    {"rep movsb, a step and a breakpoint at it", CODE(2, "\xf3\xa4\x90\xf4"),
     Trap | Resume, 0, 1, 0, true, Step, 2},
    {"nop, a step and a breakpoint behind it", CODE(1, "\x90\x90\xf4"), Trap, 1,
     1, 1, false, Step | 1, 3},
};

static void on_write_port(uc_engine *uc, uint32_t port, int size,
                          uint32_t value, void *user_data)
{
}

static void test_x86_resume_flag_behind(void)
{
    const size_t count = sizeof(endings) / sizeof(endings[0]);
    uint64_t unreachable = 0xfff00;

    for (size_t i = 0; i < count * 4; i++) {
        const struct ending *e = &endings[i / 4];
        const uint32_t flags = 2 | e->flags, data = Data, repeats = 3;
        const uint32_t at = Code + e->breakpoint, armed = 0x401;
        uint32_t number = UINT32_MAX, pc = 0, end = 0, status = 0, left = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, e->code, e->size));
        if (i & 1) {
            /* translated from the first run on */
            OK(uc_ctl_exits_enable(uc));
            OK(uc_ctl_set_exits(uc, &unreachable, 1));
        }
        if (i & 2) {
            OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_nothing, NULL, 1, 0));
        }
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_exception, &number, 1, 0));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INSN, on_write_port, NULL, 1, 0,
                       UC_X86_INS_OUT));
        OK(uc_reg_write(uc, UC_X86_REG_ESI, &data));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &data));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &repeats));
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
        if (e->breakpoint != None) {
            OK(uc_reg_write(uc, UC_X86_REG_DR0, &at));
            OK(uc_reg_write(uc, UC_X86_REG_DR7, &armed));
        }
        OK(uc_emu_start(uc, Code, 0, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EIP, &pc));
        OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &end));
        OK(uc_reg_read(uc, UC_X86_REG_DR6, &status));
        OK(uc_reg_read(uc, UC_X86_REG_ECX, &left));
        TEST_CHECK((int32_t)number == e->number && pc == Code + e->at &&
                   !(end & Resume) == !e->resume &&
                   (status & 0xe00f) == e->status && left == e->left);
        TEST_MSG("%s%s%s: exception %d at +%x, flags %x, DR6 %x, ECX %u",
                 e->name, i & 1 ? ", translated" : "",
                 i & 2 ? ", a code hook" : "", (int)number, pc - Code, end,
                 status, left);
        OK(uc_close(uc));
    }
}

/* A string instruction that a missing page interrupts has not ended. */
static void test_x86_resume_flag_held(void)
{
    uint64_t unreachable = 0xfff00;

    for (unsigned i = 0; i < 2; i++) {
        const uint32_t flags = 2 | Resume, from = Data, repeats = 3;
        const uint32_t to = Data + Size - 1;
        uint32_t end = 0, left = 0;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_X86, UC_MODE_32, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, "\xf3\xa4\xf4", 3)); /* rep movsb */
        if (i) {
            OK(uc_ctl_exits_enable(uc));
            OK(uc_ctl_set_exits(uc, &unreachable, 1));
        }
        OK(uc_reg_write(uc, UC_X86_REG_ESI, &from));
        OK(uc_reg_write(uc, UC_X86_REG_EDI, &to));
        OK(uc_reg_write(uc, UC_X86_REG_ECX, &repeats));
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &flags));
        uc_assert_err(UC_ERR_WRITE_UNMAPPED, uc_emu_start(uc, Code, 0, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_EFLAGS, &end));
        OK(uc_reg_read(uc, UC_X86_REG_ECX, &left));
        TEST_CHECK(end & Resume && left == 2);
        TEST_MSG("%s: flags %x, ECX %u", i ? "translated" : "a first run", end,
                 left);
        OK(uc_close(uc));
    }
}

/* Breakpoints are linear addresses, whatever the base of the code segment. */
static void test_x86_breakpoint_segment_base(void)
{
    uint64_t unreachable = 0xfff00;

    for (unsigned i = 0; i < 2 * 3; i++) {
        /* the breakpoint is at the offset, one behind the start, and at the
         * address that equals the offset, where there is no instruction */
        const uint16_t segment = Code >> 4;
        const uint32_t at = i / 2 == 2 ? 1 : Code + i / 2, armed = 0x401;
        const bool hit = i / 2 != 2;
        uint32_t number = 0, status = 0;
        uint16_t ip = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_X86, UC_MODE_16, &uc));
        OK(uc_mem_map(uc, 0, 0x20000, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, "\x90\x90\xf4", 3));
        if (i & 1) {
            OK(uc_ctl_exits_enable(uc));
            OK(uc_ctl_set_exits(uc, &unreachable, 1));
        }
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_exception, &number, 1, 0));
        OK(uc_reg_write(uc, UC_X86_REG_CS, &segment));
        OK(uc_reg_write(uc, UC_X86_REG_DR0, &at));
        OK(uc_reg_write(uc, UC_X86_REG_DR7, &armed));
        OK(uc_emu_start(uc, Code, 0, 10 * UC_SECOND_SCALE, 0));
        OK(uc_reg_read(uc, UC_X86_REG_IP, &ip));
        OK(uc_reg_read(uc, UC_X86_REG_DR6, &status));
        TEST_CHECK(number == hit && ip == (hit ? i / 2 : 3) &&
                   (status & 0xe00f) == hit);
        TEST_MSG("breakpoint at %x%s: exception %u at %x, DR6 %x", at,
                 i & 1 ? ", translated" : "", number, ip, status);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_x86_resume_flag_ends", test_x86_resume_flag_ends},
             {"test_x86_resume_flag_loaded", test_x86_resume_flag_loaded},
             {"test_x86_resume_flag_behind", test_x86_resume_flag_behind},
             {"test_x86_resume_flag_held", test_x86_resume_flag_held},
             {"test_x86_breakpoint_segment_base",
              test_x86_breakpoint_segment_base},
             {NULL, NULL}};
