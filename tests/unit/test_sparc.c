/* Modified by NeverD contributors, 2026-12-23: register access in a context. */
#include "unicorn_test.h"

const uint64_t code_start = 0x1000;
const uint64_t code_len = 0x4000;

static void test_virtual_read(void)
{
    uc_engine *uc;
    uint8_t u8 = 8;

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC32|UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, code_len, UC_PROT_ALL));

    uc_assert_err(UC_ERR_ARG, uc_vmem_read(uc, code_start, UC_PROT_READ, &u8, sizeof(u8)));
    OK(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
    OK(uc_vmem_read(uc, code_start, UC_PROT_READ, &u8, sizeof(u8)));
}

/* The window registers went through a pointer into the state of the CPU a
 * context was saved from, so context reads and writes reached the engine,
 * and a window change in a context left the restored engine pointing into
 * the context. */
static void test_sparc_context_windows(void)
{
    static const uint8_t code[] = {0x90, 0x02, 0x20, 0x01}; /* add %o0,1,%o0 */
    uc_engine *uc;
    uc_context *ctx;
    uint32_t o0 = 1, val = 0, psr = 0;

    OK(uc_open(UC_ARCH_SPARC, UC_MODE_SPARC32 | UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, code_len, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, sizeof(code)));
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    o0 = 2;
    OK(uc_context_reg_write(ctx, UC_SPARC_REG_O0, &o0));
    OK(uc_reg_read(uc, UC_SPARC_REG_O0, &val));
    TEST_CHECK(val == 1);
    TEST_MSG("engine o0 %u", val);
    OK(uc_context_reg_read(ctx, UC_SPARC_REG_O0, &val));
    TEST_CHECK(val == 2);
    OK(uc_context_reg_read(ctx, UC_SPARC_REG_PSR, &psr));
    psr = (psr & ~0x1fu) | 1; /* window 1 */
    OK(uc_context_reg_write(ctx, UC_SPARC_REG_PSR, &psr));
    OK(uc_context_restore(uc, ctx));
    OK(uc_context_free(ctx));
    o0 = 7;
    OK(uc_reg_write(uc, UC_SPARC_REG_O0, &o0));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_SPARC_REG_O0, &val));
    TEST_CHECK(val == 8);
    OK(uc_reg_read(uc, UC_SPARC_REG_PSR, &psr));
    TEST_CHECK((psr & 0x1f) == 1);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_sparc_context_windows", test_sparc_context_windows},
             
        {"test_virtual_read", test_virtual_read},
        {NULL, NULL}
};
