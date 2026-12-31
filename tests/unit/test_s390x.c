/* Modified by NeverD contributors, 2026-12-23: register access in a context. */
/* Modified by NeverD contributors, 2026-12-31: unaligned register buffers. */
#include "unicorn_test.h"
#include "test_register_buffer.h"

const uint64_t code_start = 0x1000;
const uint64_t code_len = 0x4000;

static void uc_common_setup(uc_engine **uc, uc_arch arch, uc_mode mode,
                            const char *code, uint64_t size)
{
    OK(uc_open(arch, mode, uc));
    OK(uc_mem_map(*uc, code_start, code_len, UC_PROT_ALL));
    OK(uc_mem_write(*uc, code_start, code, size));
}

static void test_s390x_lr(void)
{
    char code[] = "\x18\x23"; // lr %r2, %r3
    uint64_t r_pc, r_r2, r_r3 = 0x114514;
    uc_engine *uc;

    uc_common_setup(&uc, UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, code,
                    sizeof(code) - 1);

    OK(uc_reg_write(uc, UC_S390X_REG_R3, &r_r3));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code) - 1, 0, 0));

    OK(uc_reg_read(uc, UC_S390X_REG_R2, &r_r2));
    OK(uc_reg_read(uc, UC_S390X_REG_PC, &r_pc));

    TEST_CHECK(r_r2 == 0x114514);
    TEST_CHECK(r_pc == code_start + sizeof(code) - 1);

    OK(uc_close(uc));
}

/* A context holds the CPU state alone. Which FPC bits are reserved depends
 * on the CPU model, whose pointer an FPC write read past the context: FPC
 * writes are refused there. */
static void test_s390x_context_regs(void)
{
    uc_engine *uc;
    uc_context *ctx;
    uint32_t fpc = 1, val = 0;
    uint64_t r2 = 9, v64 = 0;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));
    uc_assert_err(UC_ERR_ARG, uc_context_reg_write(ctx, UC_S390X_REG_FPC, &fpc));
    OK(uc_context_reg_read(ctx, UC_S390X_REG_FPC, &val));
    OK(uc_context_reg_write(ctx, UC_S390X_REG_R2, &r2));
    OK(uc_context_reg_read(ctx, UC_S390X_REG_R2, &v64));
    TEST_CHECK(v64 == 9);
    OK(uc_context_free(ctx));
    OK(uc_close(uc));
}

static void test_s390x_register_buffers(void)
{
    uc_engine *uc;
    const uint64_t wide = 0x8102030405060708ULL;
    const uint32_t word = 0x81234567;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    check_register_buffer(uc, UC_S390X_REG_R3, &wide, sizeof(wide));
    check_register_buffer(uc, UC_S390X_REG_A7, &word, sizeof(word));
    check_register_buffer(uc, UC_S390X_REG_F2_HI, &wide, sizeof(wide));
    check_register_buffer(uc, UC_S390X_REG_CR8, &wide, sizeof(wide));
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_register_buffers", test_s390x_register_buffers},
             {"test_s390x_context_regs", test_s390x_context_regs},
             {"test_s390x_lr", test_s390x_lr}, {NULL, NULL}};
