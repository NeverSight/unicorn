/* Original ARM BE32 data endianness regression, NeverD contributors,
 * 2026-12-22. Licensed under the same terms as the Unicorn unit tests. */
#include "unicorn_test.h"

/* With UC_MODE_BIG_ENDIAN (BE32), code and data are big-endian. Data
 * endianness followed CPSR.E alone, so a CPSR write without E, a bit
 * ARMv5 does not have, made loads little-endian under big-endian code.
 * BE8 data still follows CPSR.E. */

static const uint64_t base = 0x1000;
static const uint64_t data = 0x1100;

static uint32_t load_word(uc_mode mode, bool thumb, int64_t cpsr)
{
    /* ldr r0, [r1] and ldr r0, [r1, #0], stored big-endian for BE32 code */
    static const char arm_be[] = "\xe5\x91\x00\x00";
    static const char thumb_be[] = "\x68\x08";
    static const char arm_le[] = "\x00\x00\x91\xe5";
    static const char word[] = "\x11\x22\x33\x44";
    bool be_code = (mode & UC_MODE_BIG_ENDIAN) != 0;
    uc_engine *uc;
    uint32_t r0 = 0, r1 = (uint32_t)data;

    OK(uc_open(UC_ARCH_ARM, mode | (thumb ? UC_MODE_THUMB : UC_MODE_ARM), &uc));
    OK(uc_mem_map(uc, base, 0x1000, UC_PROT_ALL));
    if (thumb) {
        OK(uc_mem_write(uc, base, thumb_be, 2));
    } else {
        OK(uc_mem_write(uc, base, be_code ? arm_be : arm_le, 4));
    }
    OK(uc_mem_write(uc, data, word, 4));
    OK(uc_reg_write(uc, UC_ARM_REG_R1, &r1));
    if (cpsr >= 0) {
        uint32_t value = (uint32_t)cpsr;
        OK(uc_reg_write(uc, UC_ARM_REG_CPSR, &value));
    }
    OK(uc_emu_start(uc, base | (thumb ? 1 : 0), 0, 0, 1));
    OK(uc_reg_read(uc, UC_ARM_REG_R0, &r0));
    OK(uc_close(uc));
    return r0;
}

static void test_arm926_be32_after_cpsr_write(void)
{
    const uc_mode mode = UC_MODE_BIG_ENDIAN | UC_MODE_ARM926;

    TEST_CHECK(load_word(mode, false, -1) == 0x11223344);
    TEST_CHECK(load_word(mode, false, 0x10) == 0x11223344);
    TEST_CHECK(load_word(mode, true, 0x30) == 0x11223344);
}

/* BE8: little-endian code, data endianness from CPSR.E. */
static void test_arm_be8_follows_cpsr_e(void)
{
    TEST_CHECK(load_word(UC_MODE_ARMBE8, false, -1) == 0x11223344);
    TEST_CHECK(load_word(UC_MODE_ARMBE8, false, 0x1d3) == 0x44332211);
}

TEST_LIST = {{"test_arm926_be32_after_cpsr_write",
              test_arm926_be32_after_cpsr_write},
             {"test_arm_be8_follows_cpsr_e", test_arm_be8_follows_cpsr_e},
             {NULL, NULL}};
