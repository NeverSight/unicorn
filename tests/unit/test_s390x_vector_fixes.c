/* Original s390x vector instruction regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
static int hook_count;

static void on_interrupt(uc_engine *uc, uint32_t intno, void *user_data)
{
    hook_count++;
    OK(uc_emu_stop(uc));
}

static uc_engine *open_with(const uint8_t *code, size_t len)
{
    uc_engine *uc;
    uc_hook hook;
    uint64_t cr0 = 0x60000, r2 = code_start;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    OK(uc_reg_write(uc, UC_S390X_REG_CR0, &cr0));
    OK(uc_reg_write(uc, UC_S390X_REG_R2, &r2));
    OK(uc_hook_add(uc, &hook, UC_HOOK_INTR, on_interrupt, NULL, 1, 0));
    hook_count = 0;
    return uc;
}

/* v[0] is the most significant doubleword */
static void set_v(uc_engine *uc, int r, uint64_t hi, uint64_t lo)
{
    OK(uc_reg_write(uc, UC_S390X_REG_F0 + r, &hi));
    OK(uc_reg_write(uc, UC_S390X_REG_F0_HI + r, &lo));
}

static void get_v(uc_engine *uc, int r, uint64_t *hi, uint64_t *lo)
{
    OK(uc_reg_read(uc, UC_S390X_REG_F0 + r, hi));
    OK(uc_reg_read(uc, UC_S390X_REG_F0_HI + r, lo));
}

/* VCKSM: the add2 whose low half went to the summed temporary computed
 * 2 * sum + word at each step. */
static void test_s390x_vcksm(void)
{
    static const uint8_t code[] = {0xe7, 0x12, 0x30, 0x00, 0x00, 0x66};
    uc_engine *uc = open_with(code, sizeof(code));
    uint64_t hi, lo;

    set_v(uc, 2, 0xffffffff00000002ULL, 0x0000000300000004ULL);
    set_v(uc, 3, 0x0000000000000005ULL, 0);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    get_v(uc, 1, &hi, &lo);
    /* 5 + 0xffffffff wraps to 4 with the carry added back in */
    TEST_CHECK(hi == 0x000000000000000eULL && lo == 0);
    TEST_MSG("v1 0x%llx 0x%llx", (unsigned long long)hi,
             (unsigned long long)lo);
    OK(uc_close(uc));
}

/* VERLL and VERLLV rotate by the count modulo the element size. */
static void test_s390x_vector_rotate_counts(void)
{
    /* verllb %v1, %v2, 9 and verllvh %v1, %v2, %v3 */
    static const uint8_t verllb[] = {0xe7, 0x12, 0x00, 0x09, 0x00, 0x33};
    static const uint8_t verllvh[] = {0xe7, 0x12, 0x30, 0x00, 0x10, 0x73};
    uc_engine *uc;
    uint64_t hi, lo;

    uc = open_with(verllb, sizeof(verllb));
    set_v(uc, 2, 0x8101010101010101ULL, 0x0101010101010101ULL);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(verllb), 0, 0));
    get_v(uc, 1, &hi, &lo);
    TEST_CHECK(hi == 0x0302020202020202ULL && lo == 0x0202020202020202ULL);
    TEST_MSG("verllb 0x%llx 0x%llx", (unsigned long long)hi,
             (unsigned long long)lo);
    OK(uc_close(uc));

    uc = open_with(verllvh, sizeof(verllvh));
    set_v(uc, 2, 0x8001800180018001ULL, 0x8001800180018001ULL);
    set_v(uc, 3, 0x0011001100110011ULL, 0x0011001100110011ULL);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(verllvh), 0, 0));
    get_v(uc, 1, &hi, &lo);
    TEST_CHECK(hi == 0x0003000300030003ULL && lo == 0x0003000300030003ULL);
    TEST_MSG("verllvh 0x%llx 0x%llx", (unsigned long long)hi,
             (unsigned long long)lo);
    OK(uc_close(uc));
}

/* VSTL of fewer than 16 bytes zeroed its source register. */
static void test_s390x_vstl_keeps_source(void)
{
    /* vstl %v1, %r3, 256(%r2): bytes 0-3 */
    static const uint8_t code[] = {0xe7, 0x13, 0x21, 0x00, 0x00, 0x3f};
    uc_engine *uc = open_with(code, sizeof(code));
    uint64_t hi, lo, r3 = 3;
    uint8_t mem[5] = {0};

    set_v(uc, 1, 0x1122334455667788ULL, 0x99aabbccddeeff00ULL);
    OK(uc_reg_write(uc, UC_S390X_REG_R3, &r3));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    get_v(uc, 1, &hi, &lo);
    OK(uc_mem_read(uc, code_start + 256, mem, sizeof(mem)));
    TEST_CHECK(hi == 0x1122334455667788ULL && lo == 0x99aabbccddeeff00ULL);
    TEST_CHECK(mem[0] == 0x11 && mem[3] == 0x44 && mem[4] == 0);
    OK(uc_close(uc));
}

/* VISTR takes the element size from M3, the VRR-a field; it read M4. */
static void test_s390x_vistr_element_size(void)
{
    /* vistrb %v1, %v2 with the reserved M4 field set to 3 */
    static const uint8_t code[] = {0xe7, 0x12, 0x00, 0x03, 0x00, 0x5c};
    uc_engine *uc = open_with(code, sizeof(code));
    uint64_t hi, lo;

    set_v(uc, 2, 0x4142004344454647ULL, 0x48494a4b4c4d4e4fULL);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    get_v(uc, 1, &hi, &lo);
    TEST_CHECK(hook_count == 0 && hi == 0x4142000000000000ULL && lo == 0);
    TEST_MSG("hooks %d v1 0x%llx 0x%llx", hook_count, (unsigned long long)hi,
             (unsigned long long)lo);
    OK(uc_close(uc));
}

/* VSLDB shifts by 0-15 bytes; a larger I4 is a specification exception. */
static void test_s390x_vsldb_range(void)
{
    static const uint8_t code[] = {0xe7, 0x12, 0x30, 0x10, 0x00, 0x77};
    uc_engine *uc = open_with(code, sizeof(code));

    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    TEST_CHECK(hook_count == 1);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_vcksm", test_s390x_vcksm},
             {"test_s390x_vector_rotate_counts", test_s390x_vector_rotate_counts},
             {"test_s390x_vstl_keeps_source", test_s390x_vstl_keeps_source},
             {"test_s390x_vistr_element_size", test_s390x_vistr_element_size},
             {"test_s390x_vsldb_range", test_s390x_vsldb_range},
             {NULL, NULL}};
