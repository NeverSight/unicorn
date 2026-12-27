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

TEST_LIST = {{"test_x86_resume_flag_ends", test_x86_resume_flag_ends},
             {NULL, NULL}};
