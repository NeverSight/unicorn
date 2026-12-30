/* Original context content regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
/* Modified by NeverD contributors, 2026-12-29: compare new and reused AMX
 * contexts after each save. */
/* Modified by NeverD contributors, 2026-12-30: restore a replaced mapping
 * after a second snapshot, with and without a copy. */
#include "unicorn_test.h"

/* uc_context_restore restores the parts UC_CTL_CONTEXT_MODE selects, and
 * fails with UC_ERR_ARG when the context does not hold one of them,
 * leaving the engine as it was. */
#define PAGE 0x1000

static uc_engine *open_engine(void)
{
    uc_engine *uc;
    const uint64_t rax = 0x1111;

    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    OK(uc_mem_map(uc, PAGE, PAGE, UC_PROT_ALL));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
    return uc;
}

static void check_rax(uc_engine *uc, uint64_t expected)
{
    uint64_t rax = 0;

    OK(uc_reg_read(uc, UC_X86_REG_RAX, &rax));
    TEST_CHECK(rax == expected);
    TEST_MSG("rax %#llx, expected %#llx", (unsigned long long)rax,
             (unsigned long long)expected);
}

/* A context saved with the CPU only has no memory map to restore. */
static void test_context_without_memory(void)
{
    uc_engine *uc = open_engine();
    uc_context *ctx;
    const uint64_t rax = 0x2222;

    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
    uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, ctx));
    check_rax(uc, 0x2222);

    /* The CPU part alone restores. */
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU));
    OK(uc_context_restore(uc, ctx));
    check_rax(uc, 0x1111);
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* A context that was never saved holds nothing. */
static void test_context_never_saved(void)
{
    uc_engine *uc = open_engine();
    uc_context *ctx;

    OK(uc_context_alloc(uc, &ctx));
    uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, ctx));
    check_rax(uc, 0x1111);
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

/* A context with both parts restores either or both. */
static void test_context_with_both_parts(void)
{
    uc_engine *uc = open_engine();
    uc_context *ctx;
    const uint64_t rax = 0x3333;
    uint8_t byte = 0x5a;

    OK(uc_mem_write(uc, PAGE, &byte, 1));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    byte = 0xa5;
    OK(uc_mem_write(uc, PAGE, &byte, 1));
    OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));

    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU));
    OK(uc_context_restore(uc, ctx));
    check_rax(uc, 0x1111);
    OK(uc_mem_read(uc, PAGE, &byte, 1));
    TEST_CHECK(byte == 0xa5);

    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
    OK(uc_context_restore(uc, ctx));
    OK(uc_mem_read(uc, PAGE, &byte, 1));
    TEST_CHECK(byte == 0x5a);
    TEST_MSG("memory byte %#x after the restore", byte);
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

static void check_word(uc_engine *uc, uint64_t address, uint32_t expected)
{
    uint32_t word = 0;

    OK(uc_mem_read(uc, address, &word, 4));
    TEST_CHECK(word == expected);
    TEST_MSG("%#x at %#x, expected %#x", word, (unsigned)address, expected);
}

/* A region that is unmapped behind the first of several snapshots stays out
 * when a later one is restored, as often as that may be, and comes back with
 * the first. */
static void test_context_unmapped_between_snapshots(void)
{
    enum { Snapshots = 4 };
    uc_engine *uc = open_engine();
    uc_context *first, *later[Snapshots];
    uint32_t word = 0x11111111, other = 0x22222222;
    int i, turn;

    OK(uc_mem_write(uc, PAGE, &word, 4));
    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
    OK(uc_context_alloc(uc, &first));
    OK(uc_context_save(uc, first));
    OK(uc_mem_unmap(uc, PAGE, PAGE));
    for (i = 0; i < Snapshots; i++) {
        OK(uc_context_alloc(uc, &later[i]));
        OK(uc_context_save(uc, later[i]));
        OK(uc_mem_map(uc, (i + 4) * PAGE, PAGE, UC_PROT_ALL));
        OK(uc_mem_write(uc, (i + 4) * PAGE, &other, 4));
    }
    for (i = Snapshots - 1; i >= 0; i--) {
        for (turn = 0; turn < 2; turn++) {
            /* another region in the place of the one that is out */
            OK(uc_mem_map(uc, PAGE, PAGE, UC_PROT_ALL));
            OK(uc_mem_write(uc, PAGE, &other, 4));
            OK(uc_context_restore(uc, later[i]));
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_mem_read(uc, PAGE, &word, 4));
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_mem_read(uc, (i + 4) * PAGE, &word, 4));
            if (i > 0) {
                check_word(uc, (i + 3) * PAGE, 0x22222222);
            }
        }
    }
    for (turn = 0; turn < 2; turn++) {
        OK(uc_context_restore(uc, first));
        check_word(uc, PAGE, 0x11111111);
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_mem_read(uc, 4 * PAGE, &word, 4));
        OK(uc_mem_write(uc, PAGE, &other, 4));
        check_word(uc, PAGE, 0x22222222);
    }
    for (i = 0; i < Snapshots; i++) {
        OK(uc_context_free(later[i]));
    }
    OK(uc_context_free(first));
    OK(uc_close(uc));
}

static void write_word(uc_engine *uc, uint64_t address, uint32_t word)
{
    OK(uc_mem_write(uc, address, &word, 4));
}

/* The newer mapping can be in the map or waiting for a restore. Neither
 * its original RAM nor a private copy belongs to the older snapshot. */
static void test_context_replaced_mapping(void)
{
    int copy, unmap;

    for (copy = 0; copy < 2; copy++) {
        for (unmap = 0; unmap < 2; unmap++) {
            uc_engine *uc = open_engine();
            uc_context *first, *second;
            uc_mem_region *regions = NULL;
            uint32_t count = 0, word;

            TEST_CASE_("copy %d, unmap %d", copy, unmap);
            OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_MEMORY));
            OK(uc_context_alloc(uc, &first));
            OK(uc_context_alloc(uc, &second));
            write_word(uc, PAGE, 1);
            OK(uc_context_save(uc, first));
            OK(uc_mem_unmap(uc, PAGE, PAGE));
            OK(uc_mem_map(uc, PAGE, 3 * PAGE, UC_PROT_ALL));
            write_word(uc, PAGE, 2);
            OK(uc_context_save(uc, second));
            if (copy) {
                write_word(uc, 2 * PAGE, 3);
            }
            if (unmap) {
                OK(uc_mem_unmap(uc, PAGE, 3 * PAGE));
            }
            OK(uc_context_restore(uc, first));
            OK(uc_mem_regions(uc, &regions, &count));
            TEST_CHECK(count == 1);
            if (count == 1) {
                TEST_CHECK(regions[0].begin == PAGE);
                TEST_CHECK(regions[0].end == 2 * PAGE - 1);
            }
            OK(uc_free(regions));
            check_word(uc, PAGE, 1);
            uc_assert_err(UC_ERR_READ_UNMAPPED,
                          uc_mem_read(uc, 2 * PAGE, &word, sizeof(word)));
            OK(uc_mem_map(uc, 2 * PAGE, PAGE, UC_PROT_ALL));
            uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, second));
            OK(uc_context_free(second));
            OK(uc_context_free(first));
            OK(uc_close(uc));
        }
    }
}

/* To restore a memory snapshot takes away the memory of those that were saved
 * later. They are refused then, and the engine stays as it is, until they are
 * saved again; what they hold of the CPU is still there. */
static void test_context_of_a_later_snapshot(void)
{
    const uint64_t rax = 0x2222, new_rax = 0x3333;
    uc_engine *uc = open_engine(), *other = open_engine();
    uc_context *first, *second, *third, *another;
    uint32_t word;
    int turn;

    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
    OK(uc_ctl_context_mode(other, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
    OK(uc_context_alloc(uc, &first));
    OK(uc_context_alloc(uc, &second));
    OK(uc_context_alloc(uc, &third));
    OK(uc_context_alloc(other, &another));
    write_word(uc, PAGE, 1);
    OK(uc_context_save(uc, first));
    for (turn = 0; turn < 3; turn++) {
        TEST_CASE_("turn %d", turn);
        write_word(uc, PAGE, 2);
        OK(uc_mem_map(uc, 4 * PAGE, PAGE, UC_PROT_ALL));
        write_word(uc, 4 * PAGE, 2);
        OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
        OK(uc_context_save(uc, second));
        write_word(uc, PAGE, 3);
        write_word(uc, 4 * PAGE, 3);
        OK(uc_context_restore(uc, second));
        check_word(uc, PAGE, 2);
        check_word(uc, 4 * PAGE, 2);

        OK(uc_context_restore(uc, first));
        check_word(uc, PAGE, 1);
        check_rax(uc, 0x1111);
        write_word(uc, PAGE, 4);
        OK(uc_reg_write(uc, UC_X86_REG_RAX, &new_rax));
        uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, second));
        check_word(uc, PAGE, 4);
        check_rax(uc, 0x3333);
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_mem_read(uc, 4 * PAGE, &word, 4));

        /* This one has the place that the second one had in the row. */
        OK(uc_context_save(uc, third));
        write_word(uc, PAGE, 5);
        uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, second));
        check_word(uc, PAGE, 5);
        OK(uc_context_restore(uc, third));
        check_word(uc, PAGE, 4);

        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU));
        OK(uc_context_restore(uc, second));
        check_rax(uc, 0x2222);
        check_word(uc, PAGE, 4);
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_context_restore(uc, first));
        check_word(uc, PAGE, 1);
        uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, third));
    }

    /* the first snapshot of another engine */
    OK(uc_context_save(other, another));
    uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, another));
    check_word(uc, PAGE, 1);
    OK(uc_context_restore(other, another));

    OK(uc_context_free(another));
    OK(uc_context_free(third));
    OK(uc_context_free(second));
    OK(uc_context_free(first));
    OK(uc_close(other));
    OK(uc_close(uc));
}

/* The next engine often gets the memory of one that has been closed. A context
 * of that one knows its registers, but no memory any more. */
static void test_context_of_a_closed_engine(void)
{
    uc_context *context, *own;
    uc_engine *uc;
    uint32_t word;
    int i;

    for (i = 0; i < 4; i++) {
        uc = open_engine();
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_mem_map(uc, 4 * PAGE, PAGE, UC_PROT_ALL));
        OK(uc_context_alloc(uc, &context));
        OK(uc_context_save(uc, context));
        OK(uc_close(uc));

        uc = open_engine();
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
        OK(uc_context_alloc(uc, &own));
        OK(uc_context_save(uc, own));
        uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, context));
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_mem_read(uc, 4 * PAGE, &word, 4));
        OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU));
        OK(uc_context_restore(uc, context));
        check_rax(uc, 0x1111);
        OK(uc_context_free(own));
        OK(uc_context_free(context));
        OK(uc_close(uc));
    }
}

/* Contexts that were saved with the same memory can be restored in any order,
 * as often as that may be. */
static void test_context_of_the_same_memory(void)
{
    uc_engine *uc = open_engine();
    uc_context *context[3];
    uint64_t rax;
    uint32_t word;
    int i, turn;

    OK(uc_ctl_context_mode(uc, UC_CTL_CONTEXT_CPU | UC_CTL_CONTEXT_MEMORY));
    write_word(uc, PAGE, 1);
    for (i = 0; i < 3; i++) {
        rax = i;
        OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
        OK(uc_context_alloc(uc, &context[i]));
        OK(uc_context_save(uc, context[i]));
    }
    for (turn = 0; turn < 12; turn++) {
        TEST_CASE_("turn %d", turn);
        i = turn * 5 % 7 % 3;
        OK(uc_context_restore(uc, context[i]));
        check_rax(uc, i);
        check_word(uc, PAGE, 1);
        uc_assert_err(UC_ERR_READ_UNMAPPED,
                      uc_mem_read(uc, 4 * PAGE, &word, 4));
        write_word(uc, PAGE, 7);
        OK(uc_mem_map(uc, 4 * PAGE, PAGE, UC_PROT_ALL));
        check_word(uc, PAGE, 7);
        if (turn == 5) {
            /* This one belongs to the memory of now. */
            OK(uc_context_save(uc, context[1]));
            OK(uc_context_restore(uc, context[0]));
            check_word(uc, PAGE, 1);
            uc_assert_err(UC_ERR_ARG, uc_context_restore(uc, context[1]));
            rax = 1;
            OK(uc_reg_write(uc, UC_X86_REG_RAX, &rax));
            OK(uc_context_save(uc, context[1]));
        }
    }
    for (i = 0; i < 3; i++) {
        OK(uc_context_free(context[i]));
    }
    OK(uc_close(uc));
}

/* What a program has had in its memory before does not get into a context,
 * which it may write to a file: two of the same state are the same. */
static void test_context_holds_the_state_only(void)
{
    enum { Blocks = 8 };
    static const struct {
        uc_arch arch;
        uc_mode mode;
    } cpus[] = {{UC_ARCH_X86, UC_MODE_64},
                {UC_ARCH_ARM64, UC_MODE_ARM},
                {UC_ARCH_ARM, UC_MODE_ARM},
                {UC_ARCH_ARM, UC_MODE_MCLASS},
                {UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_BIG_ENDIAN},
                {UC_ARCH_RISCV, UC_MODE_RISCV64},
                {UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN},
                {UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN},
                {UC_ARCH_S390X, UC_MODE_BIG_ENDIAN},
                {UC_ARCH_M68K, UC_MODE_BIG_ENDIAN},
                {UC_ARCH_TRICORE, UC_MODE_LITTLE_ENDIAN}};
    uc_context *context[2];
    unsigned i, k, turn;
    uc_engine *uc;

    for (i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
        void *old[Blocks];
        size_t size, differs = 0;

        if (!uc_arch_supported(cpus[i].arch)) {
            continue;
        }
        TEST_CASE_("engine %u", i);
        OK(uc_open(cpus[i].arch, cpus[i].mode, &uc));
        size = uc_context_size(uc);
        for (turn = 0; turn < 2; turn++) {
            for (k = 0; k < Blocks; k++) {
                old[k] = malloc(size);
                TEST_ASSERT(old[k] != NULL);
                memset(old[k], turn ? 0xc3 : 0x3c, size);
            }
            for (k = 0; k < Blocks; k++) {
                free(old[k]);
            }
            OK(uc_context_alloc(uc, &context[turn]));
            OK(uc_context_save(uc, context[turn]));
        }
        for (k = 0; k < size; k++) {
            differs += ((uint8_t *)context[0])[k] != ((uint8_t *)context[1])[k];
        }
        TEST_CHECK(differs == 0);
        TEST_MSG("%u bytes of %u differ", (unsigned)differs, (unsigned)size);
        OK(uc_context_free(context[0]));
        OK(uc_context_free(context[1]));
        OK(uc_close(uc));
    }
}

/* The tiles of an earlier save do not stay in a context either. */
static void test_context_without_tiles(void)
{
    uc_context *empty, *context, *reused;
    uint8_t tile[1024], readback[1024];
    uc_engine *uc;
    size_t size;

    if (!uc_arch_supported(UC_ARCH_X86)) {
        return;
    }
    memset(tile, 0x5a, sizeof(tile));
    OK(uc_open(UC_ARCH_X86, UC_MODE_64, &uc));
    size = uc_context_size(uc);
    OK(uc_context_alloc(uc, &empty));
    OK(uc_context_save(uc, empty));
    OK(uc_context_alloc(uc, &context));
    OK(uc_context_alloc(uc, &reused));
    OK(uc_context_save(uc, reused));
    OK(uc_reg_write(uc, UC_X86_REG_TMM3, tile));

    /* Saving live tiles into a new context or a used one must produce
     * the same image, including the other seven tiles. */
    OK(uc_context_save(uc, context));
    OK(uc_context_save(uc, reused));
    TEST_CHECK(memcmp(context, empty, size) != 0);
    TEST_CHECK(memcmp(context, reused, size) == 0);
    OK(uc_context_reg_read(context, UC_X86_REG_TMM3, readback));
    TEST_CHECK(memcmp(readback, tile, sizeof(tile)) == 0);
    OK(uc_context_reg_write(reused, UC_X86_REG_TMM7, tile));
    TEST_CHECK(memcmp(context, reused, size) != 0);
    OK(uc_context_save(uc, reused));
    TEST_CHECK(memcmp(context, reused, size) == 0);

    OK(uc_context_restore(uc, empty));
    OK(uc_context_save(uc, reused));
    TEST_CHECK(memcmp(reused, empty, size) == 0);
    OK(uc_context_free(reused));
    OK(uc_context_save(uc, context));
    TEST_CHECK(memcmp(context, empty, size) == 0);
    OK(uc_context_reg_write(context, UC_X86_REG_TMM3, tile));
    TEST_CHECK(memcmp(context, empty, size) != 0);
    OK(uc_context_save(uc, context));
    TEST_CHECK(memcmp(context, empty, size) == 0);
    OK(uc_context_free(context));
    OK(uc_context_free(empty));
    OK(uc_close(uc));
}

TEST_LIST = {
    {"test_context_without_memory", test_context_without_memory},
    {"test_context_never_saved", test_context_never_saved},
    {"test_context_with_both_parts", test_context_with_both_parts},
    {"test_context_unmapped_between_snapshots",
     test_context_unmapped_between_snapshots},
    {"test_context_of_a_later_snapshot", test_context_of_a_later_snapshot},
    {"test_context_replaced_mapping", test_context_replaced_mapping},
    {"test_context_of_a_closed_engine", test_context_of_a_closed_engine},
    {"test_context_of_the_same_memory", test_context_of_the_same_memory},
    {"test_context_holds_the_state_only", test_context_holds_the_state_only},
    {"test_context_without_tiles", test_context_without_tiles},
    {NULL, NULL}};
