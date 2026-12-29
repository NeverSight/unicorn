/* Original context content regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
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

TEST_LIST = {
    {"test_context_without_memory", test_context_without_memory},
    {"test_context_never_saved", test_context_never_saved},
    {"test_context_with_both_parts", test_context_with_both_parts},
    {"test_context_unmapped_between_snapshots",
     test_context_unmapped_between_snapshots},
    {"test_context_of_a_later_snapshot", test_context_of_a_later_snapshot},
    {"test_context_of_a_closed_engine", test_context_of_a_closed_engine},
    {"test_context_of_the_same_memory", test_context_of_the_same_memory},
    {NULL, NULL}};
