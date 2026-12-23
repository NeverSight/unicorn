/* Original s390x vector conversion regression, NeverD contributors,
 * 2026-12-23. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

static const uint64_t code_start = 0x10000;
#define NAN64 0x7ff8000000000000ULL

/* Runs code on V2's two doublewords; returns V1's and the FPC. */
static void convert(const uint8_t *code, uint64_t e0, uint64_t e1,
                    uint64_t *r0, uint64_t *r1, uint32_t *fpc)
{
    uc_engine *uc;
    uint64_t cr0 = 0x60000; /* AFP registers and the vector facility */
    uint32_t zero = 0;

    OK(uc_open(UC_ARCH_S390X, UC_MODE_BIG_ENDIAN, &uc));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, 6));
    OK(uc_reg_write(uc, UC_S390X_REG_CR0, &cr0));
    OK(uc_reg_write(uc, UC_S390X_REG_FPC, &zero));
    OK(uc_reg_write(uc, UC_S390X_REG_F2, &e0));
    OK(uc_reg_write(uc, UC_S390X_REG_F2_HI, &e1));
    OK(uc_emu_start(uc, code_start, code_start + 6, 0, 0));
    OK(uc_reg_read(uc, UC_S390X_REG_F1, r0));
    OK(uc_reg_read(uc, UC_S390X_REG_F1_HI, r1));
    OK(uc_reg_read(uc, UC_S390X_REG_FPC, fpc));
    OK(uc_close(uc));
}

/* VCGD and VCLGD gave softfloat's result for a NaN, INT64_MAX and
 * UINT64_MAX, instead of INT64_MIN and 0, and reported a source out of
 * range as invalid but not inexact. */
static void test_s390x_vector_convert_to_fixed(void)
{
    static const uint8_t vcgdb[] = {0xe7, 0x12, 0x00, 0x40, 0x30, 0xc2};
    static const uint8_t vclgdb[] = {0xe7, 0x12, 0x00, 0x40, 0x30, 0xc0};
    uint64_t r0, r1;
    uint32_t fpc;

    /* NaN and 2^70 */
    convert(vcgdb, NAN64, 0x4450000000000000ULL, &r0, &r1, &fpc);
    TEST_CHECK(r0 == 0x8000000000000000ULL && r1 == 0x7fffffffffffffffULL);
    TEST_CHECK(fpc == 0x00880000);
    TEST_MSG("vcgdb %016llx %016llx fpc %08x", (unsigned long long)r0,
             (unsigned long long)r1, fpc);

    /* NaN alone: invalid only */
    convert(vcgdb, NAN64, 0x3ff0000000000000ULL, &r0, &r1, &fpc);
    TEST_CHECK(r0 == 0x8000000000000000ULL && r1 == 1 && fpc == 0x00800000);
    TEST_MSG("vcgdb %016llx %016llx fpc %08x", (unsigned long long)r0,
             (unsigned long long)r1, fpc);

    /* NaN and -1e300 */
    convert(vclgdb, NAN64, 0xfe3a6b1d6b5d1d9bULL, &r0, &r1, &fpc);
    TEST_CHECK(r0 == 0 && r1 == 0 && fpc == 0x00880000);
    TEST_MSG("vclgdb %016llx %016llx fpc %08x", (unsigned long long)r0,
             (unsigned long long)r1, fpc);
}

TEST_LIST = {{"test_s390x_vector_convert_to_fixed",
              test_s390x_vector_convert_to_fixed},
             {NULL, NULL}};
