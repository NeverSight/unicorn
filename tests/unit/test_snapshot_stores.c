/* Original tests of the memory that a context has kept while the program goes
 * on, NeverD contributors, 2026-12-27. Licensed under the same terms as the
 * Unicorn unit tests. */
#define TEST_CASE_MAXSIZE 160
#include "run_targets.h"

/* The first store to a page that a context holds makes a copy of the page, and
 * the store goes there. A restore brings the old page back. */
enum {
    Code = 0x8000, /* within the reach of 16-bit code */
    Data = 0x20000,
    Size = 0x4000,
};

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

/* The instruction of a target that adds two, not one, or takes one away */
static void add_two(const struct run_target *t, uint8_t *instruction)
{
    static const struct {
        const char *name;
        unsigned at;
        uint8_t byte;
    } changes[] = {
        {"x86-16", 0, 0x48},  {"x86-32", 0, 0x48},   {"x86-64", 3, 2},
        {"arm64", 1, 8},      {"arm", 0, 2},         {"thumb", 0, 2},
        {"mips32", 3, 2},     {"mips64el", 0, 2},    {"riscv32", 2, 0x25},
        {"riscv64", 2, 0x25}, {"ppc32", 3, 2},       {"ppc64", 3, 2},
        {"sparc32", 3, 2},    {"sparc64", 3, 2},     {"s390x", 3, 2},
        {"m68k", 0, 0x54},    {"tricore", 1, 0x22},
    };

    memcpy(instruction, t->add, t->size);
    for (unsigned i = 0; i < LENGTH(changes); i++) {
        if (!strcmp(changes[i].name, t->name)) {
            instruction[changes[i].at] = changes[i].byte;
            return;
        }
    }
    TEST_CHECK(false);
    TEST_MSG("%s has no such instruction here", t->name);
}

/* A page of instructions is more than one block, and the first one leads to
 * the second. */
enum {
    Instructions = 1000,
    Changed = 900,
    Runs = 100, /* before the context is saved */
};

struct change {
    const struct run_target *t;
    bool wanted;
};

static void on_first(uc_engine *uc, uint64_t address, uint32_t size,
                     void *user_data)
{
    const struct change *change = user_data;
    uint8_t instruction[8];

    if (change->wanted) {
        add_two(change->t, instruction);
        OK(uc_mem_write(uc, Code + Changed * change->t->size, instruction,
                        change->t->size));
    }
}

static uint64_t run_page(uc_engine *uc, const struct run_target *t)
{
    run_target_write(uc, t->reg, 1000);
    OK(uc_emu_start(uc, Code | t->isa_bit, Code + Instructions * t->size, 0,
                    0));
    return run_target_read(uc, t->reg) - 1000;
}

/* A callback changes code that is in another block of the running page. */
static void test_blocks_of_copied_page(void)
{
    FOREACH_RUN_TARGET(t) {
        const bool down = t->arch == UC_ARCH_X86 && t->size == 1;
        const uint64_t changed = Instructions + (down ? -2 : 1);
        struct change change = {t, false};
        uc_context *context;
        uint64_t result = 0;
        uc_engine *uc;
        uc_hook hook;

        OK(uc_open(t->arch, t->mode, &uc));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL)); /* RAM in front of it */
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        run_target_fill(t, uc, Code, Instructions);
        OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, on_first, &change, Code, Code));
        for (unsigned i = 0; i < Runs; i++) {
            result = run_page(uc, t);
        }
        TEST_CHECK(result == Instructions);
        TEST_MSG("%s: %llu", t->name, (unsigned long long)result);
        OK(uc_context_alloc(uc, &context));
        OK(uc_context_save(uc, context));
        for (unsigned turn = 0; turn < 6; turn++) {
            change.wanted = turn & 1;
            result = run_page(uc, t);
            TEST_CHECK(result == (change.wanted ? changed : Instructions));
            TEST_MSG("%s, turn %u: %llu", t->name, turn,
                     (unsigned long long)result);
            OK(uc_context_restore(uc, context));
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

/* The program itself changes it, with a store that goes by the TLB and with one
 * that goes to the memory of the host at once. */
static void test_program_changes_next_block(void)
{
    /* st %r5, 0(%r2), or mvc 0(4,%r2),0(%r3); j .+6; ahi %r1, 1;
     * brct %r4, .-16 */
    static const char *const changing[] = {"\x50\x50\x20\x00\x07\x00",
                                           "\xd2\x03\x20\x00\x30\x00"};
    static const char rest[] = "\xa7\xf4\x00\x03\x07\x00\xa7\x1a\x00\x01"
                               "\xa7\x46\xff\xf8";
    enum { Next = 12, All = 20, Turns = 5, Source = Data, Other = Data + 8 };

    if (!uc_arch_supported(UC_ARCH_S390X)) {
        return;
    }
    for (unsigned i = 0; i < LENGTH(changing); i++) {
        uint64_t pswm = (uint64_t)3 << 31, source = Source, sum;
        uint64_t instruction = 0xa71a0064; /* ahi %r1, 100 */
        const uint32_t in_memory = BEINT32(0xa71a0064);
        uc_context *context;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_mem_map(uc, Data, Size, UC_PROT_ALL));
        OK(uc_mem_map(uc, Code, Size, UC_PROT_ALL));
        OK(uc_mem_write(uc, Code, changing[i], 6));
        OK(uc_mem_write(uc, Code + 6, rest, sizeof(rest) - 1));
        OK(uc_mem_write(uc, Source, &in_memory, 4));
        OK(uc_reg_write(uc, UC_S390X_REG_PSWM, &pswm));
        OK(uc_reg_write(uc, UC_S390X_REG_R3, &source));
        OK(uc_reg_write(uc, UC_S390X_REG_R5, &instruction));
        OK(uc_context_alloc(uc, &context));
        for (unsigned turn = 0; turn < 4; turn++) {
            /* The first one stores elsewhere, and leaves blocks behind. */
            uint64_t target = turn ? Code + Next : Other, left = Turns;
            const uint64_t expected = turn ? 100 * Turns : Turns;

            sum = 0;
            OK(uc_reg_write(uc, UC_S390X_REG_R1, &sum));
            OK(uc_reg_write(uc, UC_S390X_REG_R2, &target));
            OK(uc_reg_write(uc, UC_S390X_REG_R4, &left));
            OK(uc_emu_start(uc, Code, Code + All, 0, 0));
            OK(uc_reg_read(uc, UC_S390X_REG_R1, &sum));
            TEST_CHECK((uint32_t)sum == expected);
            TEST_MSG("%s, turn %u: %u, not %u", i ? "mvc" : "st", turn,
                     (uint32_t)sum, (uint32_t)expected);
            if (turn) {
                OK(uc_context_restore(uc, context));
            } else {
                OK(uc_context_save(uc, context));
            }
        }
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

TEST_LIST = {
    {"test_blocks_of_copied_page", test_blocks_of_copied_page},
    {"test_program_changes_next_block", test_program_changes_next_block},
    {NULL, NULL}};
