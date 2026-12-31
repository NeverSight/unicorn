/* Modified by NeverD contributors, 2026-12-30: share memory helpers. */
/* ARM register and memory fixtures, NeverD contributors, 2026-12-30.
 * Licensed under the same terms as the Unicorn unit tests. */
#ifndef UNICORN_TEST_ARM_VALUES_H
#define UNICORN_TEST_ARM_VALUES_H

#include "test_guest_values.h"

/* In tests shared by both execution states, read exactly the width of
 * the PC or general register before widening the value. */
static inline uint64_t arm_read_gpr(uc_engine *uc, uc_arch arch, int reg)
{
    uint64_t wide = 0;

    if (arch == UC_ARCH_ARM) {
        uint32_t word = 0;

        OK(uc_reg_read(uc, reg, &word));
        return word;
    }
    TEST_ASSERT(arch == UC_ARCH_ARM64);
    OK(uc_reg_read(uc, reg, &wide));
    return wide;
}

static inline void arm_write_le32(uc_engine *uc, uint64_t at, uint32_t value)
{
    guest_write_le32(uc, at, value);
}

static inline void arm_write_le64(uc_engine *uc, uint64_t at, uint64_t value)
{
    guest_write_le64(uc, at, value);
}

static inline uint64_t arm_read_le64(uc_engine *uc, uint64_t at)
{
    return guest_read_le64(uc, at);
}

static inline void arm_write_words(uc_engine *uc, uint64_t at,
                                   const uint32_t *words, size_t count)
{
    guest_write_le_words(uc, at, words, count);
}

static inline void arm_write_halfwords(uc_engine *uc, uint64_t at,
                                       const uint16_t *words, size_t count)
{
    guest_write_le_halfwords(uc, at, words, count);
}

#endif
