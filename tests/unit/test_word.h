/* Integer register values in tests of multiple guest widths.
 * NeverD contributors, 2026-12-30. Licensed under the same terms as the
 * Unicorn unit tests. */
#ifndef UNICORN_TEST_WORD_H
#define UNICORN_TEST_WORD_H

#include "unicorn_test.h"

/* Register values use the host byte order. A 32-bit API access to the
 * beginning of a uint64_t would use its high half on a big-endian host. */
static inline uint64_t read_word(uc_engine *uc, int reg)
{
    union {
        uint32_t u32;
        uint64_t u64;
    } value = {0};
    size_t size = sizeof(value);

    OK(uc_reg_read2(uc, reg, &value, &size));
    TEST_CHECK(size == sizeof(value.u32) || size == sizeof(value.u64));
    return size == sizeof(value.u32) ? value.u32 : value.u64;
}

static inline void write_word(uc_engine *uc, int reg, uint64_t value, bool wide)
{
    const uint32_t low = (uint32_t)value;
    const size_t bytes = wide ? sizeof(value) : sizeof(low);
    const void *p = wide ? (const void *)&value : (const void *)&low;
    size_t size = bytes;

    OK(uc_reg_write2(uc, reg, p, &size));
    TEST_CHECK(size == bytes);
}

/* General registers and the program counter on the targets in the tables. */
static inline bool wide_words(uc_arch arch, int mode)
{
    return arch == UC_ARCH_ARM64 || arch == UC_ARCH_S390X ||
           (mode & UC_MODE_64);
}
#endif
