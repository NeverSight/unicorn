/* Original PowerPC context regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;

/* A context leaves out the SPR callback table, but every register, the
 * VSX registers past that table included, still comes back, and the
 * engine still runs SPR moves afterwards. */
static void test_ppc_context_roundtrip(void)
{
    static const uint8_t code[] = {
        0x7c, 0x88, 0x02, 0xa6, /* mflr 4 */
        0x7c, 0xa9, 0x02, 0xa6, /* mfctr 5 */
    };
    uc_engine *uc;
    uc_context *ctx;
    uint64_t r3 = 0x1122334455667788ULL, lr = 0x10101010, ctr = 0x2020;
    uint64_t vs[2] = {0x0102030405060708ULL, 0x090a0b0c0d0e0f10ULL};
    uint64_t zero = 0, zero2[2] = {0, 0}, got = 0, got2[2] = {0, 0};

    OK(uc_open(UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_PPC_REG_3, &r3));
    OK(uc_reg_write(uc, UC_PPC_REG_LR, &lr));
    OK(uc_reg_write(uc, UC_PPC_REG_CTR, &ctr));
    OK(uc_reg_write(uc, UC_PPC_REG_VS0 + 20, vs));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));

    OK(uc_reg_write(uc, UC_PPC_REG_3, &zero));
    OK(uc_reg_write(uc, UC_PPC_REG_LR, &zero));
    OK(uc_reg_write(uc, UC_PPC_REG_CTR, &zero));
    OK(uc_reg_write(uc, UC_PPC_REG_VS0 + 20, zero2));

    OK(uc_context_reg_read(ctx, UC_PPC_REG_LR, &got));
    TEST_CHECK(got == lr);
    OK(uc_context_restore(uc, ctx));
    OK(uc_reg_read(uc, UC_PPC_REG_3, &got));
    TEST_CHECK(got == r3);
    OK(uc_reg_read(uc, UC_PPC_REG_VS0 + 20, got2));
    TEST_CHECK(got2[0] == vs[0] && got2[1] == vs[1]);

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_PPC_REG_4, &got));
    TEST_CHECK(got == lr);
    OK(uc_reg_read(uc, UC_PPC_REG_5, &got));
    TEST_CHECK(got == ctr);

    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

TEST_LIST = {{"test_ppc_context_roundtrip", test_ppc_context_roundtrip},
             {NULL, NULL}};
