/* Original MIPS DSP register regression, NeverD contributors, 2026-12-23.
 * Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* The register API names the DSP accumulators AC0 to AC3 and the fields
 * of DSPControl, but reading or writing them did nothing, with a
 * deprecation warning. An accumulator is now its LO and then its HI, and
 * each field reads and writes its bits of DSPControl. */

static const uint64_t code_start = 0x10000;

static uc_engine *open_dsp(const uint32_t *code, size_t n)
{
    uc_engine *uc;
    uint32_t status;

    OK(uc_open(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN, &uc));
    OK(uc_ctl_set_cpu_model(uc, UC_CPU_MIPS32_74KF));
    OK(uc_mem_map(uc, code_start, 0x1000, UC_PROT_ALL));
    OK(uc_mem_write(uc, code_start, code, n * 4));
    /* Status.MX enables the DSP ASE. */
    OK(uc_reg_read(uc, UC_MIPS_REG_CP0_STATUS, &status));
    status |= 1u << 24;
    OK(uc_reg_write(uc, UC_MIPS_REG_CP0_STATUS, &status));
    return uc;
}

static void test_mips_dsp_accumulators(void)
{
    /* mfhi $2, $ac1; mflo $3, $ac1; mthi $4, $ac2; mtlo $5, $ac2 */
    static const uint32_t code[] = {0x00201010, 0x00201812, 0x00801011,
                                    0x00a01013};
    uint32_t ac1[2] = {0x11112222, 0x33334444}, ac2[2] = {0, 0};
    uint32_t r2 = 0, r3 = 0, r4 = 0x55556666, r5 = 0x77778888;
    uc_engine *uc = open_dsp(code, 4);

    OK(uc_reg_write(uc, UC_MIPS_REG_AC1, ac1));
    OK(uc_reg_write(uc, UC_MIPS_REG_4, &r4));
    OK(uc_reg_write(uc, UC_MIPS_REG_5, &r5));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_MIPS_REG_2, &r2));
    OK(uc_reg_read(uc, UC_MIPS_REG_3, &r3));
    OK(uc_reg_read(uc, UC_MIPS_REG_AC2, ac2));
    TEST_CHECK(r2 == 0x33334444 && r3 == 0x11112222);
    TEST_MSG("hi 0x%08x lo 0x%08x", r2, r3);
    TEST_CHECK(ac2[0] == 0x77778888 && ac2[1] == 0x55556666);
    TEST_MSG("ac2 lo 0x%08x hi 0x%08x", ac2[0], ac2[1]);
    OK(uc_close(uc));
}

static void test_mips_dsp_control_fields(void)
{
    /* rddsp $6, 63; wrdsp $7, 63 */
    static const uint32_t code[] = {0x7c3f34b8, 0x7ce1fcf8};
    uint32_t pos = 0x25, scount = 0x13, carry = 1, ccond = 0xa, ouflag = 0;
    uint32_t r6 = 0, r7 = 0x05ff3fff, v;
    uc_engine *uc = open_dsp(code, 2);

    OK(uc_reg_write(uc, UC_MIPS_REG_DSPPOS, &pos));
    OK(uc_reg_write(uc, UC_MIPS_REG_DSPSCOUNT, &scount));
    OK(uc_reg_write(uc, UC_MIPS_REG_DSPCARRY, &carry));
    OK(uc_reg_write(uc, UC_MIPS_REG_DSPCCOND, &ccond));
    OK(uc_reg_write(uc, UC_MIPS_REG_DSPOUTFLAG, &ouflag));
    OK(uc_reg_write(uc, UC_MIPS_REG_7, &r7));
    OK(uc_emu_start(uc, code_start, code_start + sizeof(code), 0, 0));
    OK(uc_reg_read(uc, UC_MIPS_REG_6, &r6));
    /* pos | scount << 7 | carry << 13 | ccond << 24 */
    TEST_CHECK(r6 == 0x0a0029a5);
    TEST_MSG("rddsp 0x%08x", r6);
    /* wrdsp $7 = 0x05ff3fff wrote every field */
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPPOS, &v));
    TEST_CHECK(v == 0x3f);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPSCOUNT, &v));
    TEST_CHECK(v == 0x3f);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPCARRY, &v));
    TEST_CHECK(v == 1);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPEFI, &v));
    TEST_CHECK(v == 0);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPOUTFLAG, &v));
    TEST_CHECK(v == 0xff);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPOUTFLAG16_19, &v));
    TEST_CHECK(v == 0xf);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPOUTFLAG23, &v));
    TEST_CHECK(v == 1);
    OK(uc_reg_read(uc, UC_MIPS_REG_DSPCCOND, &v));
    TEST_CHECK(v == 0x5);
    OK(uc_close(uc));
}

TEST_LIST = {{"test_mips_dsp_accumulators", test_mips_dsp_accumulators},
             {"test_mips_dsp_control_fields", test_mips_dsp_control_fields},
             {NULL, NULL}};
