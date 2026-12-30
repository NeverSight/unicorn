/* Modified by NeverD contributors, 2026-12-30: entry addresses of both widths. */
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

/* The low word of a 32-bit entry address need not be the first word
 * of the uint64_t passed to uc_emu_start. Keep the high word for V9. */
static void test_start_pc(void)
{
    static const uint8_t add[] = {0x90, 0x02, 0x20, 0x01}; /* add %o0,1,%o0 */

    for (int wide = 0; wide <= 1; wide++) {
        const int mode = wide ? UC_MODE_SPARC64 : UC_MODE_SPARC32;
        const uint64_t base = wide ? UINT64_C(0x100012000) : 0x12000;
        const uint64_t entry = base + 0x40;
        uc_engine *uc;

        OK(uc_open(UC_ARCH_SPARC, mode | UC_MODE_BIG_ENDIAN, &uc));
        OK(uc_mem_map(uc, base, 0x2000, UC_PROT_ALL));
        OK(uc_mem_write(uc, entry, add, sizeof(add)));
        OK(uc_emu_start(uc, entry, entry + sizeof(add), 0, 0));
        if (wide) {
            uint64_t pc = 0, result = 0;

            OK(uc_reg_read(uc, UC_SPARC_REG_PC, &pc));
            OK(uc_reg_read(uc, UC_SPARC_REG_O0, &result));
            TEST_CHECK(pc == entry + sizeof(add) && result == 1);
        } else {
            uint32_t pc = 0, result = 0;

            OK(uc_reg_read(uc, UC_SPARC_REG_PC, &pc));
            OK(uc_reg_read(uc, UC_SPARC_REG_O0, &result));
            TEST_CHECK(pc == entry + sizeof(add) && result == 1);
        }
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_start_pc", test_start_pc},
             {"test_sparc_context_windows", test_sparc_context_windows},
             
        {"test_virtual_read", test_virtual_read},
        {NULL, NULL}
};
