/* ARM register and memory fixtures, NeverD contributors, 2026-12-30.
 * Licensed under the same terms as the Unicorn unit tests. */
#ifndef UNICORN_TEST_ARM_VALUES_H
#define UNICORN_TEST_ARM_VALUES_H

#include "unicorn_test.h"
#include <stdlib.h>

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

/* uc_mem_write copies bytes. Keep each instruction or descriptor in guest
 * byte order, even when the host uses the opposite order. Register values
 * passed to uc_reg_write stay in host order. */
static inline void arm_write_le32(uc_engine *uc, uint64_t at, uint32_t value)
{
    const uint32_t word = LEINT32(value);

    OK(uc_mem_write(uc, at, &word, sizeof(word)));
}

static inline void arm_write_le64(uc_engine *uc, uint64_t at, uint64_t value)
{
    const uint64_t word = LEINT64(value);

    OK(uc_mem_write(uc, at, &word, sizeof(word)));
}

static inline uint64_t arm_read_le64(uc_engine *uc, uint64_t at)
{
    uint64_t value = 0;

    OK(uc_mem_read(uc, at, &value, sizeof(value)));
    return LEINT64(value);
}

/* Preserve the order of the words and the extent of the single write. */
static inline void arm_write_words(uc_engine *uc, uint64_t at,
                                   const uint32_t *words, size_t count)
{
#ifdef HOST_WORDS_BIGENDIAN
    uint32_t *data = calloc(count, sizeof(*data));

    TEST_ASSERT(data != NULL);
    for (size_t i = 0; i < count; i++) {
        data[i] = LEINT32(words[i]);
    }
    OK(uc_mem_write(uc, at, data, count * sizeof(*data)));
    free(data);
#else
    OK(uc_mem_write(uc, at, words, count * sizeof(*words)));
#endif
}

/* Thumb instructions are sequences of little-endian halfwords. */
static inline void arm_write_halfwords(uc_engine *uc, uint64_t at,
                                       const uint16_t *words, size_t count)
{
#ifdef HOST_WORDS_BIGENDIAN
    uint8_t *data = calloc(count, sizeof(*words));

    TEST_ASSERT(data != NULL);
    for (size_t i = 0; i < count; i++) {
        data[2 * i] = (uint8_t)words[i];
        data[2 * i + 1] = (uint8_t)(words[i] >> 8);
    }
    OK(uc_mem_write(uc, at, data, count * sizeof(*words)));
    free(data);
#else
    OK(uc_mem_write(uc, at, words, count * sizeof(*words)));
#endif
}

#endif
