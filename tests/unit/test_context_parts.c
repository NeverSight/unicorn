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

TEST_LIST = {
    {"test_context_without_memory", test_context_without_memory},
    {"test_context_never_saved", test_context_never_saved},
    {"test_context_with_both_parts", test_context_with_both_parts},
    {"test_context_unmapped_between_snapshots",
     test_context_unmapped_between_snapshots},
    {NULL, NULL}};
