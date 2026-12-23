/* Original s390x miscellaneous-instruction-extensions 2 and 3 test,
 * NeverD contributors, 2026-12-23. Licensed under the same terms as the
 * Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000, data_start = 0x20000;

static uc_engine *open_with(const uint8_t *code, size_t len)
{
    uc_engine *uc;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_map(uc, data_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, len));
    return uc;
}

static uint64_t reg(uc_engine *uc, int r)
{
    uint64_t v = 0;
    OK(uc_reg_read(uc, UC_S390X_REG_R0 + r, &v));
    return v;
}

static void set_reg(uc_engine *uc, int r, uint64_t v)
{
    OK(uc_reg_write(uc, UC_S390X_REG_R0 + r, &v));
}

static unsigned cc(uc_engine *uc)
{
    uint64_t pswm = 0;
    OK(uc_reg_read(uc, UC_S390X_REG_PSWM, &pswm));
    return (pswm >> 44) & 3;
}

/* The logical operations with complement, SELECT and the full POPCNT. */
static void test_s390x_mie3_logical_select(void)
{
    static const uint8_t code[] = {
        0xb9, 0xf5, 0x30, 0x12, /* ncrk %r1, %r2, %r3 */
        0xb9, 0x64, 0x30, 0x42, /* nngrk %r4, %r2, %r3 */
        0xb9, 0x76, 0x30, 0x52, /* nork %r5, %r2, %r3 */
        0xb9, 0x67, 0x30, 0x62, /* nxgrk %r6, %r2, %r3 */
        0xb9, 0x65, 0x30, 0x72, /* ocgrk %r7, %r2, %r3 */
        0xb9, 0x20, 0x00, 0x23, /* cgr %r2, %r3: low, cc 1 */
        0xb9, 0xe3, 0x34, 0x82, /* selgr %r8, %r2, %r3, 4 */
        0xb9, 0xe3, 0x32, 0x92, /* selgr %r9, %r2, %r3, 2 */
        0xb9, 0xc0, 0x34, 0xa2, /* selfhr %r10, %r2, %r3, 4 */
        0xb9, 0xe1, 0x80, 0xb2, /* popcnt %r11, %r2, 8 */
    };
    uc_engine *uc = open_with(code, sizeof(code));

    set_reg(uc, 1, 0x1111111100000000ULL);
    set_reg(uc, 2, 0xf0f0f0f0ff00ff00ULL);
    set_reg(uc, 3, 0x0ff00ff0f0f0f0f0ULL);
    set_reg(uc, 10, 0x123456789abcdef0ULL);
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    TEST_CHECK(reg(uc, 1) == 0x111111110f000f00ULL);
    TEST_CHECK(reg(uc, 4) == 0xff0fff0f0fff0fffULL);
    TEST_CHECK(reg(uc, 5) == 0x00000000000f000fULL);
    TEST_CHECK(reg(uc, 6) == 0x00ff00fff00ff00fULL);
    TEST_CHECK(reg(uc, 7) == 0xf0fff0ffff0fff0fULL);
    TEST_CHECK(reg(uc, 8) == 0xf0f0f0f0ff00ff00ULL);
    TEST_CHECK(reg(uc, 9) == 0x0ff00ff0f0f0f0f0ULL);
    TEST_CHECK(reg(uc, 10) == 0xf0f0f0f09abcdef0ULL);
    TEST_CHECK(reg(uc, 11) == 32);
    OK(uc_close(uc));
}

/* The multiplies: overflow condition codes and the signed 128-bit
 * product. */
static void test_s390x_mie2_multiply(void)
{
    static const uint8_t msrkc[] = {0xb9, 0xfd, 0x30, 0x12};
    static const uint8_t msgc[] = {0xe3, 0x10, 0xc0, 0x00, 0x00, 0x83};
    static const uint8_t mgrk[] = {0xb9, 0xec, 0x50, 0x24};
    static const uint8_t two62[8] = {0x40, 0, 0, 0, 0, 0, 0, 0};
    uc_engine *uc;

    uc = open_with(msrkc, sizeof(msrkc));
    set_reg(uc, 2, 0x7fffffff);
    set_reg(uc, 3, 2);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK((uint32_t)reg(uc, 1) == 0xfffffffe && cc(uc) == 3);
    set_reg(uc, 2, (uint64_t)-3);
    set_reg(uc, 3, 5);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK((uint32_t)reg(uc, 1) == (uint32_t)-15 && cc(uc) == 1);
    OK(uc_close(uc));

    uc = open_with(msgc, sizeof(msgc));
    OK(uc_mem_write(uc, data_start, two62, sizeof(two62)));
    set_reg(uc, 12, data_start);
    set_reg(uc, 1, 2);
    OK(uc_emu_start(uc, code_start, code_start + 6, 0, 0));
    TEST_CHECK(reg(uc, 1) == 0x8000000000000000ULL && cc(uc) == 3);
    OK(uc_close(uc));

    uc = open_with(mgrk, sizeof(mgrk));
    set_reg(uc, 4, (uint64_t)-2);
    set_reg(uc, 5, 0x7fffffffffffffffULL);
    OK(uc_emu_start(uc, code_start, code_start + 4, 0, 0));
    TEST_CHECK(reg(uc, 2) == 0xffffffffffffffffULL && reg(uc, 3) == 2);
    TEST_MSG("mgrk %016llx %016llx", (unsigned long long)reg(uc, 2),
             (unsigned long long)reg(uc, 3));
    OK(uc_close(uc));
}

/* Halfword arithmetic, BRANCH INDIRECT ON CONDITION and MOVE RIGHT TO
 * LEFT. */
static void test_s390x_mie_memory(void)
{
    static const uint8_t code[] = {
        0xe3, 0x10, 0xc0, 0x00, 0x00, 0x38, /* agh %r1, 0(%r12) */
        0xe3, 0x10, 0xc0, 0x02, 0x00, 0x39, /* sgh %r1, 2(%r12) */
        0xe3, 0x10, 0xc0, 0x04, 0x00, 0x3c, /* mgh %r1, 4(%r12) */
        0xe5, 0x0a, 0xc0, 0x11, 0xc0, 0x10, /* mvcrl 17(%r12), 16(%r12) */
        0xe3, 0xf0, 0xc0, 0x08, 0x00, 0x47, /* bic 15, 8(%r12) */
        0xa7, 0xd9, 0x00, 0x01,             /* lghi %r13, 1 (skipped) */
        0xa7, 0xd9, 0x00, 0x4d,             /* lghi %r13, 77 */
    };
    uint8_t data[24] = {0x80, 0x00, 0x00, 0x03, 0xff, 0xfe, 0, 0,
                        0, 0, 0, 0, 0, 0, 0, 0,
                        'A', 'B', 'C', 'D', 'E', 'F', 0, 0};
    const uint64_t target = code_start + 34;
    uc_engine *uc = open_with(code, sizeof(code));
    uint8_t moved[6];

    for (int i = 0; i < 8; i++) {
        data[8 + i] = (uint8_t)(target >> (56 - 8 * i));
    }
    OK(uc_mem_write(uc, data_start, data, sizeof(data)));
    set_reg(uc, 12, data_start);
    set_reg(uc, 1, 100);
    set_reg(uc, 0, 3); /* four bytes */
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    TEST_CHECK(reg(uc, 1) == 65342);
    TEST_MSG("r1 %lld", (long long)reg(uc, 1));
    TEST_CHECK(reg(uc, 13) == 77);
    OK(uc_mem_read(uc, data_start + 16, moved, sizeof(moved)));
    TEST_CHECK(!memcmp(moved, "AABCDF", 6));
    TEST_MSG("moved %.6s", moved);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_s390x_mie3_logical_select", test_s390x_mie3_logical_select},
             {"test_s390x_mie2_multiply", test_s390x_mie2_multiply},
             {"test_s390x_mie_memory", test_s390x_mie_memory},
             {NULL, NULL}};
