/* Original SPARC64 context regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The SPARC64 engine gave its CPU context no size, so a context saved and
 * restored nothing at all. */
static void test_sparc64_context_restores(void)
{
    uc_engine *uc;
    uc_context *ctx;
    uint64_t g1 = 0x1234, o0 = 0x5678, pc = 0x10000, got = 0;

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC64 | UC_MODE_BIG_ENDIAN, &uc));
    TEST_CHECK(uc_context_size(uc) > 1024);
    OK(uc_reg_write(uc, UC_SPARC_REG_G1, &g1));
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    OK(uc_reg_write(uc, UC_SPARC_REG_PC, &pc));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));

    g1 = o0 = 0;
    pc = 0x20000;
    OK(uc_reg_write(uc, UC_SPARC_REG_G1, &g1));
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    OK(uc_reg_write(uc, UC_SPARC_REG_PC, &pc));

    OK(uc_context_restore(uc, ctx));
    OK(uc_reg_read(uc, UC_SPARC_REG_G1, &got));
    TEST_CHECK(got == 0x1234);
    OK(uc_reg_read(uc, UC_SPARC_REG_O0, &got));
    TEST_CHECK(got == 0x5678);
    OK(uc_reg_read(uc, UC_SPARC_REG_PC, &got));
    TEST_CHECK(got == 0x10000);
    /* The context reads registers as the engine does. */
    OK(uc_context_reg_read(ctx, UC_SPARC_REG_G1, &got));
    TEST_CHECK(got == 0x1234);

    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

TEST_LIST = {{"test_sparc64_context_restores", test_sparc64_context_restores},
             {NULL, NULL}};
