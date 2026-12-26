/* Original tests of block hooks where a run ends, NeverD contributors,
 * 2026-12-25. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* A run ends in front of the instruction at its end address. The block that
 * begins there is not executed, so its hooks are not told of it, also when an
 * earlier run has left that block translated. */
enum { Code = 0x10000, Size = 0x1000, Max = 8 };

struct program {
    const char *name;
    uc_arch arch;
    int mode;
    unsigned block;   /* the size of a block, which adds 1 to a register and */
    const char *code; /* branches to the next one */
    unsigned add;     /* the size of its first instruction */
};

static const struct program programs[] = {
    {"x86", UC_ARCH_X86, UC_MODE_32, 3, "\x40\xeb\0", 1},
    {"x86-64", UC_ARCH_X86, UC_MODE_64, 5, "\x48\xff\xc0\xeb\0", 3},
    {"arm64", UC_ARCH_ARM64, UC_MODE_ARM, 8, "\0\4\0\x91\1\0\0\x14", 4},
    {"arm", UC_ARCH_ARM, UC_MODE_ARM, 8, "\1\0\x80\xe2\xff\xff\xff\xea", 4},
    {"mips", UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, 12,
     "\x24\x42\0\1\x10\0\0\1\0\0\0\0", 4},
    {"sparc", UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, 12,
     "\x90\2\x20\1\x12\x80\0\2\1\0\0\0", 4},
    {"ppc", UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, 8,
     "\x38\x63\0\1\x48\0\0\4", 4},
    {"riscv", UC_ARCH_RISCV, UC_MODE_RISCV64, 8, "\x13\5\x15\0\x6f\0\x40\0", 4},
    {"s390x", UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, 10,
     "\xa7\x2a\0\1\xa7\xf4\0\3\7\7", 4},
    {"m68k", UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, 6, "\x52\x80\x60\0\0\2", 2},
};

static struct {
    unsigned count;
    uint64_t at[Max];
} told;

static void on_block(uc_engine *uc, uint64_t at, uint32_t size, void *user_data)
{
    if (told.count < Max) {
        told.at[told.count] = at;
    }
    told.count++;
}

/* Runs to the block UNTIL, or to the instruction behind its first one. */
static void check(uc_engine *uc, const struct program *p, unsigned until,
                  bool inside, const char *when)
{
    const uint64_t end = Code + until * p->block + (inside ? p->add : 0);
    const unsigned expected = until + inside;

    memset(&told, 0, sizeof(told));
    OK(uc_emu_start(uc, Code, end, 0, 0));
    TEST_CHECK(told.count == expected);
    TEST_MSG("%s, a run to +%x %s: %u blocks told, not %u", p->name,
             (unsigned)(end - Code), when, told.count, expected);
    for (unsigned i = 0; i < told.count && i < expected; i++) {
        TEST_CHECK(told.at[i] == Code + i * p->block);
        TEST_MSG("%s, a run to +%x %s: block %u is +%x", p->name,
                 (unsigned)(end - Code), when, i,
                 (unsigned)(told.at[i] - Code));
    }
}

static void test_run_end_block_is_not_told(void)
{
    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        const struct program *p = &programs[i];

        if (!uc_arch_supported(p->arch)) {
            continue;
        }
        for (unsigned until = 1; until < 4; until++) {
            uc_engine *uc;
            uc_hook hook;

            OK(uc_open(p->arch, p->mode, &uc));
            OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
            for (unsigned k = 0; k < Max; k++) {
                OK(uc_mem_write(uc, Code + k * p->block, p->code, p->block));
            }
            OK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, on_block, NULL, 1, 0));
            check(uc, p, until, false, "at first");
            check(uc, p, until, true, "at first");
            for (unsigned k = 0; k < 50; k++) {
                check(uc, p, 5, false, "past it");
            }
            check(uc, p, until, false, "behind runs past it");
            check(uc, p, until, true, "behind runs past it");
            check(uc, p, until, false, "again");
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {{"test_run_end_block_is_not_told", test_run_end_block_is_not_told},
             {NULL, NULL}};
