/* Original AArch64 acquire and release alignment regression, NeverD
 * contributors, 2026-12-22. Licensed under the same terms as the Unicorn
 * unit tests. */
/* Modified by NeverD contributors, 2026-12-30: little-endian guest bytes. */
#include "test_arm_values.h"

/* Without FEAT_LSE2, which no model of this fork has, load-acquire and
 * store-release need an address aligned to the access size; otherwise
 * they take an Alignment fault, as the exclusives and atomics already
 * did. LDAR, STLR, LDAPR, LDAPUR and STLUR completed instead. */

static const uint64_t code_start = 0x1000;
static const uint64_t data_start = 0x10000;

static uc_err run_word(uint32_t insn, uint64_t x1, uint64_t *x0, uint64_t *pc)
{
    uc_engine *uc;
    uint64_t data = 0x1122334455667788ULL;
    uc_err err;

    *x0 = 0x5a5a5a5a5a5a5a5aULL;
    OK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x1000, UC_PROT_ALL));
    arm_write_le32(uc, code_start, insn);
    arm_write_le64(uc, data_start, data);
    OK(uc_reg_write(uc, UC_ARM64_REG_X0, x0));
    OK(uc_reg_write(uc, UC_ARM64_REG_X1, &x1));
    err = uc_emu_start(uc, code_start, code_start + 4, 0, 0);
    OK(uc_reg_read(uc, UC_ARM64_REG_X0, x0));
    OK(uc_reg_read(uc, UC_ARM64_REG_PC, pc));
    OK(uc_close(uc));
    return err;
}

static const struct {
    const char *name;
    uint32_t insn;
    int is_load;
} ops[] = {
    {"ldar w0, [x1]", 0x88dffc20, 1},
    {"ldar x0, [x1]", 0xc8dffc20, 1},
    {"ldarh w0, [x1]", 0x48dffc20, 1},
    {"stlr w0, [x1]", 0x889ffc20, 0},
    {"stlrh w0, [x1]", 0x489ffc20, 0},
    {"ldapr w0, [x1]", 0xb8bfc020, 1},
    {"ldapur w0, [x1]", 0x99400020, 1},
    {"ldapursh x0, [x1]", 0x59800020, 1},
    {"stlur x0, [x1]", 0xd9000020, 0},
};

static void test_arm64_acquire_release_unaligned(void)
{
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        uint64_t x0, pc;

        TEST_CHECK(run_word(ops[i].insn, data_start + 1, &x0, &pc) ==
                   UC_ERR_EXCEPTION);
        TEST_MSG("%s", ops[i].name);
        TEST_CHECK(pc == code_start);
        TEST_CHECK(x0 == 0x5a5a5a5a5a5a5a5aULL);
    }
}

static void test_arm64_acquire_release_aligned(void)
{
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        uint64_t x0, pc;

        TEST_CHECK(run_word(ops[i].insn, data_start, &x0, &pc) == UC_ERR_OK);
        TEST_MSG("%s", ops[i].name);
        TEST_CHECK(pc == code_start + 4);
        if (ops[i].is_load) {
            TEST_CHECK(x0 != 0x5a5a5a5a5a5a5a5aULL);
        }
    }
}

TEST_LIST = {{"test_arm64_acquire_release_unaligned",
              test_arm64_acquire_release_unaligned},
             {"test_arm64_acquire_release_aligned",
              test_arm64_acquire_release_aligned},
             {NULL, NULL}};
