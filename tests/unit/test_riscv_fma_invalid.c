/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original RISC-V fused multiply-add invalid operation regression, NeverD
 * contributors, 2026-12-23. Licensed under the same terms as the Unicorn
 * unit tests. */
#include "test_guest_values.h"

static const uint64_t code_start = 0x10000;

/* An infinity times zero is an invalid operation in a fused multiply-add
 * even when the addend is a quiet NaN; the flag was not set. */
static void test_riscv_fma_inf_zero_qnan(void)
{
    static const uint32_t fmadd = 0x6ac5f543; /* fmadd.d fa0, fa1, fa2, fa3 */
    uc_engine *uc;
    uint64_t inf = 0x7ff0000000000000ULL, zero = 0, qnan = 0x7ff8000000000001ULL;
    uint64_t mstatus = 0, result = 0, fflags = 0, none = 0;

    OK(uc_open(UC_ARCH_RISCV, UC_MODE_RISCV64, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_RISCV64_SIFIVE_U54));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le32(uc, code_start, fmadd);
    /* Turn the FPU on: mstatus.FS = Initial */
    OK(uc_reg_read(uc, UC_RISCV_REG_MSTATUS, &mstatus));
    mstatus |= 1ULL << 13;
    OK(uc_reg_write(uc, UC_RISCV_REG_MSTATUS, &mstatus));
    OK(uc_reg_write(uc, UC_RISCV_REG_FCSR, &none));
    OK(uc_reg_write(uc, UC_RISCV_REG_FA1, &inf));
    OK(uc_reg_write(uc, UC_RISCV_REG_FA2, &zero));
    OK(uc_reg_write(uc, UC_RISCV_REG_FA3, &qnan));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_RISCV_REG_FA0, &result));
    OK(uc_reg_read(uc, UC_RISCV_REG_FFLAGS, &fflags));
    TEST_CHECK(result == 0x7ff8000000000000ULL); /* the canonical NaN */
    TEST_CHECK(fflags == 0x10);                  /* NV */
    TEST_MSG("result %016llx fflags %llx", (unsigned long long)result,
             (unsigned long long)fflags);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_riscv_fma_inf_zero_qnan", test_riscv_fma_inf_zero_qnan},
             {NULL, NULL}};
