/* Original s390x code hook flags regression, NeverD contributors, 2026-12-22.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The translator keeps the condition code lazily. After a code hook the
 * block kept its own view of it, ignoring a PSW mask the hook wrote, and a
 * fault in the hooked instruction restored that view over the write. */

static const uint64_t code_start = 0x10000;

#define CC_SHIFT 44
#define CC_MASK (3ULL << CC_SHIFT)

/* lghi %r1,1; cghi %r1,2: condition code 1 */
static const char compare[] = "\xa7\x19\x00\x01\xa7\x1f\x00\x02";
/* ipm %r2; nopr */
static const char record[] = "\xb2\x22\x00\x20\x07\x00";
/* lg %r3,0x2000, which is not mapped */
static const char load[] = "\xe3\x30\x00\x00\x02\x04";

#define AT (code_start + sizeof(compare) - 1)

static uc_engine *machine(const char *tail, size_t tail_len)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, compare, sizeof(compare) - 1));
    OK(uc_mem_write(uc, AT, tail, tail_len));
    return uc;
}

static void read_cc(uc_engine *uc, uint64_t address, uint32_t size,
                    void *user_data)
{
    uint64_t pswm = 0;

    OK(uc_reg_read(uc, UC_S390X_REG_PSWM, &pswm));
    *(uint64_t *)user_data = (pswm & CC_MASK) >> CC_SHIFT;
}

static void write_cc_2(uc_engine *uc, uint64_t address, uint32_t size,
                       void *user_data)
{
    uint64_t pswm = 0;

    OK(uc_reg_read(uc, UC_S390X_REG_PSWM, &pswm));
    pswm = (pswm & ~CC_MASK) | (2ULL << CC_SHIFT);
    OK(uc_reg_write(uc, UC_S390X_REG_PSWM, &pswm));
}

static void test_s390x_hook_cc_read(void)
{
    uc_engine *uc = machine(record, sizeof(record) - 1);
    uc_hook hook;
    uint64_t cc = 0xff;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, read_cc, &cc, AT, AT));
    OK(uc_emu_start(uc, code_start, AT + sizeof(record) - 1, 0, 0));
    TEST_CHECK(cc == 1);
    OK(uc_close(uc));
}

/* ipm copies the condition code into bits 28 and 29. */
static void test_s390x_hook_cc_write(void)
{
    uc_engine *uc = machine(record, sizeof(record) - 1);
    uc_hook hook;
    uint64_t r2 = 0;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, write_cc_2, NULL, AT, AT));
    OK(uc_emu_start(uc, code_start, AT + sizeof(record) - 1, 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_R2, &r2));
    TEST_CHECK(((r2 >> 28) & 3) == 2);
    TEST_MSG("r2 0x%llx", (unsigned long long)r2);
    OK(uc_close(uc));
}

static void test_s390x_hook_cc_write_then_fault(void)
{
    uc_engine *uc = machine(load, sizeof(load) - 1);
    uc_hook hook;
    uint64_t pswm = 0;

    OK(uc_hook_add(uc, &hook, UC_HOOK_CODE, write_cc_2, NULL, AT, AT));
    TEST_CHECK(uc_emu_start(uc, code_start, AT + sizeof(load) - 1, 0, 0) !=
               UC_ERR_OK);
    OK(uc_reg_read(uc, UC_S390X_REG_PSWM, &pswm));
    TEST_CHECK((pswm & CC_MASK) >> CC_SHIFT == 2);
    TEST_MSG("pswm 0x%llx", (unsigned long long)pswm);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_hook_cc_read", test_s390x_hook_cc_read},
             {"test_s390x_hook_cc_write", test_s390x_hook_cc_write},
             {"test_s390x_hook_cc_write_then_fault",
              test_s390x_hook_cc_write_then_fault},
             {NULL, NULL}};
