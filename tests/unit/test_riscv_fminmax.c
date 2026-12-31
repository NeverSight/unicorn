/* Modified by NeverD contributors, 2026-12-30: guest byte order. */
/* Original RISC-V FMIN and FMAX regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"

/* From version 2.2 of the F extension, FMIN and FMAX return the number when
 * the other operand is a signaling NaN, raising invalid; they returned the
 * canonical NaN. */

static const uint64_t code_start = 0x10000;

enum { NV = 0x10 };

static const uint64_t snan_s = 0xffffffff7f800001ULL;
static const uint64_t qnan_s = 0xffffffff7fc00000ULL;
static const uint64_t three_s = 0xffffffff40400000ULL;
static const uint64_t snan_d = 0x7ff4000000000000ULL;
static const uint64_t two_d = 0x4000000000000000ULL;

static void run(int model, uint32_t insn, uint64_t rs1, uint64_t rs2,
                uint64_t *result, uint64_t *fflags)
{
    uc_engine *uc;
    uint64_t mstatus = 0, none = 0;

    OK(uc_open(UC_ARCH_RISCV, UC_MODE_RISCV64, &uc));
    OK(uc_ctl_set_cpu_model(uc, model));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le32(uc, code_start, insn);
    /* the FPU on: mstatus.FS = Initial */
    OK(uc_reg_read(uc, UC_RISCV_REG_MSTATUS, &mstatus));
    mstatus |= 1ULL << 13;
    OK(uc_reg_write(uc, UC_RISCV_REG_MSTATUS, &mstatus));
    OK(uc_reg_write(uc, UC_RISCV_REG_FCSR, &none));
    OK(uc_reg_write(uc, UC_RISCV_REG_FA7, &rs1));
    OK(uc_reg_write(uc, UC_RISCV_REG_FS0, &rs2));
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    OK(uc_reg_read(uc, UC_RISCV_REG_FA6, result));
    OK(uc_reg_read(uc, UC_RISCV_REG_FFLAGS, fflags));
    OK(uc_close(uc));
}

static void test_riscv_fminmax_signaling(void)
{
    static const struct {
        int model;
        uint32_t insn;
        uint64_t rs1, rs2, result, fflags;
    } cases[] = {
        /* fmin.s fa6, fa7, fs0 */
        {UC_CPU_RISCV64_ANY, 0x28888853, snan_s, three_s, three_s, NV},
        {UC_CPU_RISCV64_ANY, 0x28888853, qnan_s, three_s, three_s, 0},
        {UC_CPU_RISCV64_ANY, 0x28888853, snan_s, qnan_s, qnan_s, NV},
        /* fmax.s fa6, fa7, fs0 */
        {UC_CPU_RISCV64_ANY, 0x28889853, snan_s, three_s, three_s, NV},
        /* fmin.d and fmax.d fa6, fa7, fs0 */
        {UC_CPU_RISCV64_ANY, 0x2a888853, snan_d, two_d, two_d, NV},
        {UC_CPU_RISCV64_ANY, 0x2a889853, snan_d, two_d, two_d, NV},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint64_t result = 0, fflags = 0;

        run(cases[i].model, cases[i].insn, cases[i].rs1, cases[i].rs2,
            &result, &fflags);
        TEST_CHECK(result == cases[i].result && fflags == cases[i].fflags);
        TEST_MSG("case %u: %llx flags %llx", (unsigned)i,
                 (unsigned long long)result, (unsigned long long)fflags);
    }
}

/* The SiFive models implement privileged 1.10, and with it F 2.0, whose
 * minNum gives the canonical NaN for a signaling NaN. Every model ran as
 * 1.11: the default privileged specification replaced the model's. The
 * 1.10 models also lack CSR 0x321, which 1.11 here keeps as mscounteren. */
static void test_riscv_sifive_priv_1_10(void)
{
    static const uint32_t csrr_0x321 = 0x32102573; /* csrr a0, 0x321 */
    uint64_t result = 0, fflags = 0;

    run(UC_CPU_RISCV64_SIFIVE_U54, 0x28888853, snan_s, three_s, &result,
        &fflags);
    TEST_CHECK(result == qnan_s && fflags == NV);
    TEST_MSG("u54: %llx flags %llx", (unsigned long long)result,
             (unsigned long long)fflags);

    for (int i = 0; i < 2; i++) {
        uc_engine *uc;
        uc_err err;

        OK(uc_open(UC_ARCH_RISCV, UC_MODE_RISCV64, &uc));
        OK(uc_ctl_set_cpu_model(uc, i ? UC_CPU_RISCV64_SIFIVE_U54
                                      : UC_CPU_RISCV64_ANY));
        OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
        guest_write_le32(uc, code_start, csrr_0x321);
        err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);
        TEST_CHECK(err == (i ? UC_ERR_EXCEPTION : UC_ERR_OK));
        TEST_MSG("model %d: %s", i, uc_strerror(err));
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_riscv_fminmax_signaling", test_riscv_fminmax_signaling},
             {"test_riscv_sifive_priv_1_10", test_riscv_sifive_priv_1_10},
             {NULL, NULL}};
