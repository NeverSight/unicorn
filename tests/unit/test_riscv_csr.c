/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original RISC-V CSR regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

/* The register API accessed CSRs with the hart's own privilege. Once the
 * guest had dropped to U-mode, reading an M-mode CSR failed silently: the
 * read returned success with an unset value, and a write was dropped. */

static const uint64_t mcode = 0x1000;
static const uint64_t ucode = 0x2000;

/* csrw mscratch, t0; csrw mcounteren, t1; csrw scounteren, t2;
 * csrw mepc, t3; csrc mstatus, t4 (MPP = U); mret */
static const uint32_t to_user[] = {0x34029073, 0x30631073, 0x10639073,
                                   0x341e1073, 0x300eb073, 0x30200073};

static void reg_write64(uc_engine *uc, int reg, uint64_t value)
{
    OK(uc_reg_write(uc, reg, &value));
}

static uint64_t reg_read64(uc_engine *uc, int reg)
{
    uint64_t value = 0x5a5a5a5a5a5a5a5aULL;
    OK(uc_reg_read(uc, reg, &value));
    return value;
}

/* Enters U-mode at ucode with the given counter enables; leaves the hart
 * stopped at ucode. */
static uc_engine *enter_user(const uint32_t *user, size_t user_len,
                             uint64_t mcounteren, uint64_t scounteren)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_RISCV, UC_MODE_RISCV64, &uc));
    OK(uc_mem_map(uc, mcode, 0x2000, UC_PROT_ALL));
    guest_write_le_words(uc, mcode, to_user,
                         sizeof(to_user) / sizeof(*to_user));
    guest_write_le_words(uc, ucode, user, user_len / sizeof(*user));
    reg_write64(uc, UC_RISCV_REG_T0, 0x1234);
    reg_write64(uc, UC_RISCV_REG_T1, mcounteren);
    reg_write64(uc, UC_RISCV_REG_T2, scounteren);
    reg_write64(uc, UC_RISCV_REG_T3, ucode);
    reg_write64(uc, UC_RISCV_REG_T4, 0x1800);
    OK(uc_emu_start(uc, mcode, ucode, 0, 0));
    return uc;
}

static void test_riscv_csr_api_in_user_mode(void)
{
    static const uint32_t nops[] = {0x00000013, 0x00000013};
    uc_engine *uc = enter_user(nops, sizeof(nops), 0, 0);

    TEST_CHECK(reg_read64(uc, UC_RISCV_REG_PC) == ucode);
    TEST_CHECK(reg_read64(uc, UC_RISCV_REG_MSCRATCH) == 0x1234);
    reg_write64(uc, UC_RISCV_REG_MSCRATCH, 0x5678);
    TEST_CHECK(reg_read64(uc, UC_RISCV_REG_MSCRATCH) == 0x5678);
    OK(uc_close(uc));
}

/* csrr a1, cycle; addi a2, x0, 1 */
static const uint32_t read_cycle[] = {0xc00025f3, 0x00100613};
/* csrr a1, hpmcounter3; addi a2, x0, 1 */
static const uint32_t read_hpm3[] = {0xc03025f3, 0x00100613};

static uc_err run_user_read(const uint32_t *user, uint64_t mcounteren,
                            uint64_t scounteren, uint64_t *a2)
{
    uc_engine *uc = enter_user(user, 2 * sizeof(uint32_t), mcounteren,
                               scounteren);
    uc_err err = uc_emu_start(uc, ucode, ucode + 2 * sizeof(uint32_t), 0, 0);

    *a2 = reg_read64(uc, UC_RISCV_REG_A2);
    OK(uc_close(uc));
    return err;
}

/* In U-mode a counter read needs its bit in mcounteren and, as S-mode is
 * present, in scounteren; without them it is an illegal instruction. It
 * used to retire on every privileged spec after 1.9.1. */
static void test_riscv_user_counter_enable(void)
{
    uint64_t a2;

    uc_assert_err(UC_ERR_EXCEPTION, run_user_read(read_cycle, 0, 0, &a2));
    TEST_CHECK(a2 == 0);
    uc_assert_err(UC_ERR_EXCEPTION, run_user_read(read_cycle, 1, 0, &a2));
    TEST_CHECK(a2 == 0);
    OK(run_user_read(read_cycle, 1, 1, &a2));
    TEST_CHECK(a2 == 1);
    uc_assert_err(UC_ERR_EXCEPTION, run_user_read(read_hpm3, 1, 1, &a2));
    OK(run_user_read(read_hpm3, 8, 8, &a2));
    TEST_CHECK(a2 == 1);
}

/* The register API reads counters whatever the enables say. */
static void test_riscv_counter_api_read(void)
{
    static const uint32_t nops[] = {0x00000013, 0x00000013};
    uc_engine *uc = enter_user(nops, sizeof(nops), 0, 0);
    uint64_t cycle = 0;

    OK(uc_reg_read(uc, UC_RISCV_REG_CYCLE, &cycle));
    OK(uc_close(uc));
}

TEST_LIST = {{"test_riscv_csr_api_in_user_mode",
              test_riscv_csr_api_in_user_mode},
             {"test_riscv_user_counter_enable", test_riscv_user_counter_enable},
             {"test_riscv_counter_api_read", test_riscv_counter_api_read},
             {NULL, NULL}};
