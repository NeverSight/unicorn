/* Original tests of the range of a hook, NeverD contributors, 2026-12-26.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A hook is called for the addresses from BEGIN to END, both included, or for
 * all of them if BEGIN is the larger one. What a hook with a range is told
 * must be what one without a range is told of these addresses. */
enum { Code = 0x4000, Data = 0x8000, Size = 0x4000, Warm = 200, Max = 16 };

struct program {
    const char *name;
    uc_arch arch;
    int mode;
    int pointer;      /* the register with the address of the data */
    uint64_t last;    /* the last address that it can use without paging */
    unsigned length;  /* load from +0, store to +4, branch to the next one, */
    const char *code; /* no operation */
};

static const struct program programs[] = {
    {"x86-16", UC_ARCH_X86, UC_MODE_16, UC_X86_REG_DI, 0xffff, 8,
     "\x8b\5\x89\x45\4\xeb\0\x90"},
    {"x86", UC_ARCH_X86, UC_MODE_32, UC_X86_REG_EDI, 0xffffffff, 8,
     "\x8b\7\x89\x47\4\xeb\0\x90"},
    {"x86-64", UC_ARCH_X86, UC_MODE_64, UC_X86_REG_RDI, 0x7fffffffffff, 8,
     "\x8b\7\x89\x47\4\xeb\0\x90"},
    {"arm64", UC_ARCH_ARM64, UC_MODE_ARM, UC_ARM64_REG_X3, UINT64_MAX, 16,
     "\x62\0\x40\xb9\x62\4\0\xb9\1\0\0\x14\x1f\x20\3\xd5"},
    {"ppc", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, UC_PPC_REG_4,
     0xffffffff, 16, "\x80\x64\0\0\x90\x64\0\4\x48\0\0\4\x60\0\0\0"},
};

struct calls {
    unsigned count;
    uint64_t at[Max];
};

static void record(struct calls *c, uint64_t at)
{
    if (c->count < Max) {
        c->at[c->count] = at;
    }
    c->count++;
}

static void on_code(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    record(user_data, at);
}

static void on_memory(uc_engine *uc, uc_mem_type type, uint64_t at, int size,
                      int64_t value, void *user_data)
{
    record(user_data, at);
}

/* What a hook with this range is told, by code that is executed for the first
 * time or has been translated with the hook in place. */
static struct calls run(const struct program *p, int type, uint64_t data,
                        uint64_t begin, uint64_t end, unsigned warm)
{
    struct calls told = {0};
    uc_engine *uc;
    uc_hook hook;
    void *callback = type == UC_HOOK_CODE || type == UC_HOOK_BLOCK
                         ? (void *)on_code
                         : (void *)on_memory;

    OK(uc_open(p->arch, p->mode, &uc));
    OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
    OK(uc_mem_map(uc, data & ~(uint64_t)(Size - 1), Size,
                  UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(uc, Code, p->code, p->length));
    OK(uc_reg_write(uc, p->pointer, &data));
    OK(uc_hook_add(uc, &hook, type, callback, &told, begin, end));
    for (unsigned i = 0; i <= warm; i++) {
        told.count = 0;
        OK(uc_emu_start(uc, Code, Code + p->length, 0, 0));
    }
    OK(uc_close(uc));
    return told;
}

static void check(const struct program *p, int type, uint64_t data,
                  const struct calls *all, uint64_t begin, uint64_t end,
                  unsigned warm)
{
    const struct calls told = run(p, type, data, begin, end, warm);
    struct calls expected = {0};

    for (unsigned i = 0; i < all->count; i++) {
        if (begin > end || (all->at[i] >= begin && all->at[i] <= end)) {
            record(&expected, all->at[i]);
        }
    }
    TEST_CHECK(told.count == expected.count &&
               !memcmp(told.at, expected.at, sizeof(told.at[0]) * told.count));
    TEST_MSG("%s, hook type %d from %" PRIx64 " to %" PRIx64
             ", %u runs before: told of %u, not %u",
             p->name, type, begin, end, warm, told.count, expected.count);
}

static void check_ranges(const struct program *p, int type, uint64_t data,
                         unsigned count)
{
    const struct calls all = run(p, type, data, 1, 0, 0);

    TEST_CHECK(all.count == count);
    TEST_MSG("%s, hook type %d: told of %u, not %u", p->name, type, all.count,
             count);
    if (all.count != count) {
        return;
    }
    for (unsigned warm = 0; warm <= Warm; warm += Warm) {
        const uint64_t first = all.at[0], last = all.at[count - 1];

        check(p, type, data, &all, 0, UINT64_MAX, warm);
        check(p, type, data, &all, UINT64_MAX, 0, warm);
        check(p, type, data, &all, UINT64_MAX, UINT64_MAX, warm);
        check(p, type, data, &all, 0, 0, warm);
        check(p, type, data, &all, first, last, warm);
        for (unsigned i = 0; i < count; i++) {
            const uint64_t at = all.at[i];

            check(p, type, data, &all, at, at, warm);
            check(p, type, data, &all, 0, at, warm);
            check(p, type, data, &all, at, UINT64_MAX, warm);
            check(p, type, data, &all, at + 1, last + 1, warm);
            if (at) {
                check(p, type, data, &all, 0, at - 1, warm);
                check(p, type, data, &all, at - 1, at, warm);
                check(p, type, data, &all, at, at - 1, warm);
            }
        }
    }
}

static void test_ranges(void)
{
    static const struct {
        int type;
        unsigned count;
    } hooks[] = {{UC_HOOK_CODE, 4},
                 {UC_HOOK_BLOCK, 2},
                 {UC_HOOK_MEM_READ, 1},
                 {UC_HOOK_MEM_WRITE, 1},
                 {UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, 2}};

    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        for (size_t j = 0; j < sizeof(hooks) / sizeof(hooks[0]); j++) {
            uc_engine *uc;

            if (uc_open(programs[i].arch, programs[i].mode, &uc)) {
                break;
            }
            OK(uc_close(uc));
            check_ranges(&programs[i], hooks[j].type, Data, hooks[j].count);
        }
    }
}

/* The ends of the address space are addresses like others. */
static void test_ends_of_memory(void)
{
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        const struct program *p = &programs[i];
        const int type = UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE;
        uc_engine *uc;

        if (uc_open(p->arch, p->mode, &uc)) {
            continue;
        }
        OK(uc_close(uc));
        check_ranges(p, type, 0, 2);
        check_ranges(p, type, p->last - 7, 2);
    }
}

TEST_LIST = {{"ranges", test_ranges},
             {"ends_of_memory", test_ends_of_memory},
             {NULL, NULL}};
