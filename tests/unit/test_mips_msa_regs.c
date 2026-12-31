/* Modified by NeverD contributors, 2026-12-30: code and register widths. */
/* Original MIPS MSA register access regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "test_guest_values.h"
#include "test_word.h"

static const uint64_t code_start = 0x10000;

/* A CPU with MSA enabled: Config5.MSAEn set from kernel mode, then
 * Status.CU1 and Status.FR. */
static uc_engine *open_msa_on(uc_mode mode, int cpu)
{
    static const uint32_t setup[] = {
        0x40088005, /* mfc0 $8, $16, 5 */
        0x3c090800, /* lui $9, 0x0800 */
        0x01094025, /* or $8, $8, $9 */
        0x40888005, /* mtc0 $8, $16, 5 */
        0x000000c0, /* ehb */
    };
    uc_engine *uc;
    uint64_t status;

    OK(uc_open(UC_ARCH_MIPS, mode | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, cpu));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    guest_write_le_words(uc, code_start, setup,
                         sizeof(setup) / sizeof(*setup));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(setup), 0, 0));
    status = read_word(uc, UC_MIPS_REG_CP0_STATUS);
    status |= (1u << 29) | (1u << 26);
    write_word(uc, UC_MIPS_REG_CP0_STATUS, status, mode & UC_MODE_MIPS64);
    return uc;
}

static uc_engine *open_msa(void)
{
    return open_msa_on(UC_MODE_MIPS32, UC_CPU_MIPS32_P5600);
}

static void run(uc_engine *uc, uint32_t insn)
{
    guest_write_le32(uc, code_start + 0x100, insn);
    OK(uc_emu_start(uc, code_start + 0x100, code_start + 0x104, 0, 0));
}

/* W0-W31 were in the register list but neither read nor written. */
static void test_mips_msa_vector_regs(void)
{
    uc_engine *uc = open_msa();
    uint64_t w1[2] = {0x0000000100000002ULL, 0x8000000000000003ULL};
    uint64_t w2[2] = {0x0000001000000020ULL, 0x8000000000000030ULL};
    uint64_t w3[2] = {0x5555555555555555ULL, 0x5555555555555555ULL};
    uint64_t f3 = 0, f1 = 0x1122334455667788ULL;

    OK(uc_reg_write(uc, UC_MIPS_REG_W1, w1));
    OK(uc_reg_write(uc, UC_MIPS_REG_W2, w2));
    run(uc, 0x786208ce); /* addv.d $w3, $w1, $w2 */
    OK(uc_reg_read(uc, UC_MIPS_REG_W3, w3));
    TEST_CHECK(w3[0] == 0x0000001100000022ULL && w3[1] == 0x33ULL);
    TEST_MSG("w3 %016llx %016llx", (unsigned long long)w3[1],
             (unsigned long long)w3[0]);

    /* An FPR is the low half of the vector register of the same number. */
    OK(uc_reg_read(uc, UC_MIPS_REG_F3, &f3));
    TEST_CHECK(f3 == w3[0]);
    OK(uc_reg_write(uc, UC_MIPS_REG_F1, &f1));
    OK(uc_reg_read(uc, UC_MIPS_REG_W1, w1));
    TEST_CHECK(w1[0] == f1 && w1[1] == 0x8000000000000003ULL);

    OK(uc_close(uc));
}

/* MSACSR had no register; writing it sets the MSA rounding mode. */
static void test_mips_msa_csr(void)
{
    uc_engine *uc = open_msa();
    uint64_t one[2] = {0x3f8000003f800000ULL, 0x3f8000003f800000ULL};
    uint64_t tiny[2] = {0x3080000030800000ULL, 0x3080000030800000ULL};
    uint64_t w4[2] = {0, 0};
    uint32_t csr = 2, back = 0, gpr = 0, bad = (1u << 7) | (1u << 12);

    OK(uc_reg_write(uc, UC_MIPS_REG_W1, one));
    OK(uc_reg_write(uc, UC_MIPS_REG_W2, tiny));
    OK(uc_reg_write(uc, UC_MIPS_REG_MSACSR, &csr)); /* round up */
    run(uc, 0x7802091b); /* fadd.w $w4, $w1, $w2 */
    OK(uc_reg_read(uc, UC_MIPS_REG_W4, w4));
    TEST_CHECK(w4[0] == 0x3f8000013f800001ULL && w4[1] == w4[0]);
    TEST_MSG("w4 %016llx %016llx", (unsigned long long)w4[1],
             (unsigned long long)w4[0]);

    /* inexact: the cause and the flag */
    OK(uc_reg_read(uc, UC_MIPS_REG_MSACSR, &back));
    TEST_CHECK(back == (2u | (1u << 12) | (1u << 2)));
    TEST_MSG("msacsr 0x%x", back);
    run(uc, 0x787e0a59); /* cfcmsa $9, $1 */
    OK(uc_reg_read(uc, UC_MIPS_REG_9, &gpr));
    TEST_CHECK(gpr == back);

    /* An enabled cause would raise an exception: refused, as for FCSR. */
    uc_assert_err(UC_ERR_EXCEPTION,
                  uc_reg_write(uc, UC_MIPS_REG_MSACSR, &bad));
    OK(uc_reg_read(uc, UC_MIPS_REG_MSACSR, &csr));
    TEST_CHECK(csr == back);

    OK(uc_close(uc));
}

static void on_exception(uc_engine *uc, uint32_t number, void *user_data)
{
    *(uint32_t *)user_data = number;
    OK(uc_emu_stop(uc));
}

/* COPY_U.D does not exist: a doubleword has nothing to extend. It did nothing,
 * and a build with assertions ended the host. */
static void test_mips64_msa_copy_u(void)
{
    enum { Reserved = 20 };
    static const struct {
        const char *name;
        uint32_t word, exception;
        uint64_t result;
    } rows[] = {
        {"copy_s.w $13, $w10[1]", 0x78b15359, 0, 0xffffffff80000001},
        {"copy_u.w $13, $w10[1]", 0x78f15359, 0, 0x80000001},
        {"copy_s.d $13, $w10[1]", 0x78b95359, 0, 0x8000000300000004},
        {"copy_u.d $13, $w10[1]", 0x78f95359, Reserved, 0x5555},
    };

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        uc_engine *uc = open_msa_on(UC_MODE_MIPS64, UC_CPU_MIPS64_I6400);
        uint64_t w10[2] = {0x8000000100000002, 0x8000000300000004};
        uint64_t r13 = 0x5555;
        uint32_t number = 0;
        uc_hook hook;

        OK(uc_reg_write(uc, UC_MIPS_REG_W10, w10));
        OK(uc_reg_write(uc, UC_MIPS_REG_13, &r13));
        OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_exception, &number, 1, 0));
        run(uc, rows[i].word);
        OK(uc_reg_read(uc, UC_MIPS_REG_13, &r13));
        TEST_CHECK(number == rows[i].exception && r13 == rows[i].result);
        TEST_MSG("%s: exception %u, $13 is %llx", rows[i].name, number,
                 (unsigned long long)r13);
        OK(uc_close(uc));
    }
}

TEST_LIST = {{"test_mips_msa_vector_regs", test_mips_msa_vector_regs},
             {"test_mips_msa_csr", test_mips_msa_csr},
             {"test_mips64_msa_copy_u", test_mips64_msa_copy_u},
             {NULL, NULL}};
