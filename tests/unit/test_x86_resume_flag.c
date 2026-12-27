/* Original tests of the resume flag, NeverD contributors, 2026-12-25. Licensed
 * under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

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
};

enum { Runs, Hooked, Stopped, Steps, Ways };

static const char *const ways[] = {"one run", "a code hook", "a stop behind it",
                                   "steps"};

static unsigned stop_at;

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    uint64_t *flags = user_data;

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
        const uint64_t data = Data, set = 0x202 | Resume;
        uint64_t flags = 0, seen = 0, pc = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, p->code, p->size));
        OK(uc_reg_write(uc, UC_X86_REG_RSI, &data));
        OK(uc_reg_write(uc, UC_X86_REG_EFLAGS, &set));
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
        OK(uc_mem_write(uc, Stack, frame16, sizeof(frame16)));
    } else {
        OK(uc_mem_write(uc, Stack, frame, sizeof(frame)));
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
        const uint32_t code = 8, data = 0x10;
        uint32_t task[26] = {0};

        task[8] = Target;
        task[9] = image;
        task[14] = 0x6000;
        for (unsigned i = 18; i < 24; i++) {
            task[i] = i == 19 ? code : data;
        }
        OK(uc_mem_write(uc, Gdt, gdt, sizeof(gdt)));
        OK(uc_mem_write(uc, NewTask, task, sizeof(task)));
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

TEST_LIST = {{"test_x86_resume_flag_ends", test_x86_resume_flag_ends},
             {"test_x86_resume_flag_loaded", test_x86_resume_flag_loaded},
             {NULL, NULL}};
