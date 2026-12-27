/* Original s390x CONVERT TO BINARY and MONITOR CALL regression, NeverD
 * contributors, 2026-12-23. Licensed under the same terms as the Unicorn
 * unit tests. */
#include "unicorn_test.h"

/* CVB, CVBY, CVBG and MC raised an operation exception: the translator had
 * no entries for them. */

static const uint64_t code_start = 0x10000;
static int hook_count;
static uint32_t hook_intno;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    hook_intno = intno;
    OK(uc_emu_stop(uc));
}

static uc_engine *open_with(const uint8_t *code, size_t len)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t r2 = code_start;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    OK(uc_reg_write(uc, UC_S390X_REG_R2, &r2));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    return uc;
}

static void write_be64(uc_engine *uc, uint64_t address, uint64_t value)
{
    uint8_t bytes[8];

    for (size_t i = 0; i < sizeof(bytes); i++) {
        bytes[i] = (uint8_t)(value >> (56 - 8 * i));
    }
    OK(uc_mem_write(uc, address, bytes, sizeof(bytes)));
}

static void test_s390x_cvb(void)
{
    /* cvb %r1, 256(%r2) */
    static const uint8_t code[] = {0x4f, 0x10, 0x21, 0x00};
    static const struct {
        uint64_t packed;
        uint32_t value;
    } cases[] = {
        {0x000000000012345cULL, 12345},
        {0x000000000012345dULL, (uint32_t)-12345},
        {0x000000002147483cULL, 2147483},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uc_engine *uc = open_with(code, sizeof(code));
        uint64_t r1 = 0xaaaaaaaa55555555ULL;

        write_be64(uc, code_start + 256, cases[i].packed);
        OK(uc_reg_write(uc, UC_S390X_REG_R1, &r1));
        OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
        OK(uc_reg_read(uc, UC_S390X_REG_R1, &r1));
        TEST_CHECK(hook_count == 0 &&
                   r1 == (0xaaaaaaaa00000000ULL | cases[i].value));
        TEST_MSG("%zu: r1 0x%llx", i, (unsigned long long)r1);
        OK(uc_close(uc));
    }

    /* an invalid digit is a data exception */
    {
        uc_engine *uc = open_with(code, sizeof(code));

        write_be64(uc, code_start + 256, 0x00000000001a345cULL);
        OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
        TEST_CHECK(hook_count == 1 && hook_intno == 3);
        OK(uc_close(uc));
    }
}

static void test_s390x_cvbg(void)
{
    /* cvbg %r1, 256(%r2) with -1234567890123456789 */
    static const uint8_t code[] = {0xe3, 0x10, 0x21, 0x00, 0x00, 0x0e};
    static const uint8_t packed[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                       0x12, 0x34, 0x56, 0x78, 0x90, 0x12,
                                       0x34, 0x56, 0x78, 0x9d};
    uc_engine *uc = open_with(code, sizeof(code));
    uint64_t r1 = 0;

    OK(uc_mem_write(uc, code_start + 256, packed, sizeof(packed)));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_R1, &r1));
    TEST_CHECK(hook_count == 0 && r1 == (uint64_t)-1234567890123456789LL);
    TEST_MSG("r1 %lld", (long long)r1);
    OK(uc_close(uc));
}

static void test_s390x_mc(void)
{
    /* mc 0, 3; mc 0, 19 */
    static const uint8_t mc3[] = {0xaf, 0x03, 0x00, 0x00};
    static const uint8_t mc19[] = {0xaf, 0x13, 0x00, 0x00};
    uc_engine *uc;
    uint64_t pc = 0, cr8;

    /* class 3 disabled in CR8: nothing happens */
    uc = open_with(mc3, sizeof(mc3));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(mc3), 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_PC, &pc));
    TEST_CHECK(hook_count == 0 && pc == code_start + 4);
    OK(uc_close(uc));

    /* enabled: a monitor event program interruption */
    uc = open_with(mc3, sizeof(mc3));
    cr8 = 0x8000 >> 3;
    OK(uc_reg_write(uc, UC_S390X_REG_CR8, &cr8));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(mc3), 0, 0));
    TEST_CHECK(hook_count == 1 && hook_intno == 3);
    OK(uc_close(uc));

    /* a class above 15 is a specification exception */
    uc = open_with(mc19, sizeof(mc19));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(mc19), 0, 0));
    TEST_CHECK(hook_count == 1 && hook_intno == 3);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_cvb", test_s390x_cvb},
             {"test_s390x_cvbg", test_s390x_cvbg},
             {"test_s390x_mc", test_s390x_mc},
             {NULL, NULL}};
