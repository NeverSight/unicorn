/* Original tests of callbacks at the look-up of the next block, NeverD
 * contributors, 2026-12-25. Licensed under the same terms as the Unicorn unit
 * tests. */
#include "run_targets.h"

enum {
    Code = 0x4000,
    From = 0x7000, /* of a branch to Next */
    Next = 0x8000, /* the first byte of a page */
    Elsewhere = 0x9000,
    Far = 0xc000, /* from Next, for any page size */
    Size = 0x8000,
    Before = 4, /* instructions in front of the branch */
    After = 6,  /* and at the new PC */
    Block = 10, /* at Next, where the known block ends */
    Last = 20,  /* at Next, where a hook stops the run */
};

/* Branches over 0x1000 bytes, with their delay slots. */
static const struct branch {
    uc_arch arch;
    int mode;
    unsigned size;
    const char *code;
    unsigned count; /* of instructions */
} branches[] = {
    {UC_ARCH_X86, UC_MODE_16, 3, "\xe9\xfd\x0f", 1},
    {UC_ARCH_X86, UC_MODE_32, 5, "\xe9\xfb\x0f\0\0", 1},
    {UC_ARCH_X86, UC_MODE_64, 5, "\xe9\xfb\x0f\0\0", 1},
    {UC_ARCH_ARM64, UC_MODE_ARM, 4, "\x00\x04\x00\x14", 1},
    {UC_ARCH_ARM, UC_MODE_ARM, 4, "\xfe\x03\x00\xea", 1},
    {UC_ARCH_ARM, UC_MODE_THUMB, 4, "\x00\xf0\xfe\xbf", 1},
    {UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN, 8,
     "\x10\x00\x03\xff\x00\x00\x00\x00", 2},
    {UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN, 8,
     "\xff\x03\x00\x10\x00\x00\x00\x00", 2},
    {UC_ARCH_RISCV, UC_MODE_RISCV32, 4, "\x6f\x10\x00\x00", 1},
    {UC_ARCH_RISCV, UC_MODE_RISCV64, 4, "\x6f\x10\x00\x00", 1},
    {UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN, 4, "\x48\x00\x10\x00",
     1},
    {UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, 4, "\x48\x00\x10\x00",
     1},
    {UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, 8,
     "\x10\x80\x04\x00\x01\x00\x00\x00", 2},
    {UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, 8,
     "\x10\x80\x04\x00\x01\x00\x00\x00", 2},
    {UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, 4, "\xa7\xf4\x08\x00", 1},
    {UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, 4, "\x60\x00\x0f\xfe", 1},
    {UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN, 4, "\x1d\x00\x00\x08", 1},
};

static const struct branch no_branch;

static const struct branch *branch_of(const struct run_target *t)
{
    for (size_t i = 0; i < sizeof(branches) / sizeof(branches[0]); i++) {
        if (branches[i].arch == t->arch && branches[i].mode == t->mode) {
            return &branches[i];
        }
    }
    TEST_ASSERT(false);
    return NULL;
}

/* A page of code that is another one by the next run, after a flush of the
 * TLB: the block in front of it is known to go on in the old one. */
static bool on_mapped(uc_engine *uc, uint64_t address, uc_mem_type type,
                      uc_tlb_entry *result, void *user_data)
{
    const uint64_t *next = user_data;

    result->paddr = address >= Next ? address - Next + *next : address;
    result->perms = UC_PROT_ALL;
    return true;
}

static void test_another_page(void)
{
    enum { Other = Code + Size };

    FOREACH_RUN_TARGET(t)
    {
        for (int branch = 0; branch < 2; branch++) {
            const struct branch *b = branch ? branch_of(t) : &no_branch;
            const uint64_t begin =
                (b->size ? From : Next) - (uint64_t)Before * t->size;
            const uint64_t isa_bit = (uint64_t)t->isa_bit;
            uint64_t next = Next;
            uc_engine *uc;
            uc_hook hook;

            OK(uc_open(t->arch, t->mode, &uc));
            OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
            OK(uc_mem_map(uc, Other, 0x4000, UC_PROT_ALL));
            OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            OK(uc_hook_add(uc, &hook, UC_HOOK_TLB_FILL, on_mapped, &next, 1,
                           0));
            run_target_fill(t, uc, begin, Before);
            if (b->size) {
                OK(uc_mem_write(uc, From, b->code, b->size));
            }
            run_target_fill(t, uc, Next, 32);
            OK(uc_mem_write(uc, Other, t->loop, t->loop_size));
            for (int i = 0; i < 102; i++) {
                const unsigned expected = i & 1 ? Before : Before + After;
                unsigned value;

                next = i & 1 ? Other : Next;
                OK(uc_ctl_flush_tlb(uc));
                run_target_write(uc, t->reg, 0);
                OK(uc_emu_start(uc, begin | isa_bit, 0, 0,
                                Before + b->count + After));
                value = (unsigned)run_target_read(uc, t->reg);
                TEST_CHECK(value == expected);
                TEST_MSG("%s%s, run %d: register %u, not %u", t->name,
                         branch ? ", by a branch" : "", i, value, expected);
                if (value != expected) {
                    break;
                }
            }
            OK(uc_close(uc));
        }
    }
}

TEST_LIST = {
    {"test_another_page", test_another_page},
    {NULL, NULL},
};
