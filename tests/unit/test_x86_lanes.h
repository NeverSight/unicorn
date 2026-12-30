/* x86 register and memory fixtures, NeverD contributors, 2026-12-30.
 * Licensed under the same terms as the Unicorn unit tests. */
#ifndef UNICORN_TEST_X86_LANES_H
#define UNICORN_TEST_X86_LANES_H

#include "unicorn_test.h"
#include <stdlib.h>
#include <string.h>

static inline uint64_t load_x86_le(const uint8_t *bytes, size_t element_bytes)
{
    uint64_t value = 0;

    TEST_ASSERT(element_bytes && element_bytes <= sizeof(value));
    for (size_t i = 0; i < element_bytes; ++i) {
        value |= (uint64_t)bytes[i] << (8 * i);
    }
    return value;
}

static inline void store_x86_le(uint8_t *bytes, size_t element_bytes,
                                uint64_t value)
{
    TEST_ASSERT(element_bytes && element_bytes <= sizeof(value));
    for (size_t i = 0; i < element_bytes; ++i) {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
}

/* In a register the API accepts native uint64_t values, low qword first.
 * Change the order of the elements inside each qword, keeping each native
 * element intact. In memory each element instead holds little-endian bytes.
 * Both conversions are their own inverse. */
static inline void copy_x86_groups(void *out, const void *in, size_t size,
                                   size_t group, size_t element)
{
    TEST_ASSERT(element && group && group % element == 0 && size % group == 0);
#ifdef HOST_WORDS_BIGENDIAN
    const uint8_t *src = in;
    uint8_t *dst = out;

    for (size_t base = 0; base < size; base += group) {
        for (size_t i = 0; i < group; i += element) {
            memcpy(dst + base + i, src + base + group - i - element, element);
        }
    }
#else
    memcpy(out, in, size);
#endif
}

static inline size_t x86_vector_bytes(int reg)
{
    if (reg >= UC_X86_REG_XMM0 && reg <= UC_X86_REG_XMM31) {
        return 16;
    }
    if (reg >= UC_X86_REG_YMM0 && reg <= UC_X86_REG_YMM31) {
        return 32;
    }
    TEST_ASSERT(reg >= UC_X86_REG_ZMM0 && reg <= UC_X86_REG_ZMM31);
    return 64;
}

static inline uc_err x86_write_vector(uc_engine *uc, int reg, const void *src,
                                      size_t element)
{
    uint64_t qwords[8];
    const size_t bytes = x86_vector_bytes(reg);
    size_t size = bytes;
    uc_err err;

    copy_x86_groups(qwords, src, size, sizeof(qwords[0]), element);
    err = uc_reg_write2(uc, reg, qwords, &size);
    if (err == UC_ERR_OK) {
        TEST_CHECK(size == bytes);
    }
    return err;
}

static inline uc_err x86_read_vector(uc_engine *uc, int reg, void *dst,
                                     size_t element)
{
    uint64_t qwords[8];
    size_t size = sizeof(qwords);
    uc_err err = uc_reg_read2(uc, reg, qwords, &size);

    if (err == UC_ERR_OK) {
        TEST_ASSERT(size == x86_vector_bytes(reg));
        copy_x86_groups(dst, qwords, size, sizeof(qwords[0]), element);
    }
    return err;
}

/* Keep each guest memory operation a single API call, even when the
 * access crosses a page or visits a device. */
static inline uc_err x86_write_values(uc_engine *uc, uint64_t address,
                                      const void *src, size_t size,
                                      size_t element)
{
#ifdef HOST_WORDS_BIGENDIAN
    uint8_t *bytes = malloc(size);
    uc_err err;

    TEST_ASSERT(bytes != NULL);
    copy_x86_groups(bytes, src, size, element, 1);
    err = uc_mem_write(uc, address, bytes, size);
    free(bytes);
    return err;
#else
    TEST_ASSERT(element && size % element == 0);
    return uc_mem_write(uc, address, src, size);
#endif
}

static inline uc_err x86_read_values(uc_engine *uc, uint64_t address, void *dst,
                                     size_t size, size_t element)
{
#ifdef HOST_WORDS_BIGENDIAN
    uint8_t *bytes = malloc(size);
    uc_err err;

    TEST_ASSERT(bytes != NULL);
    err = uc_mem_read(uc, address, bytes, size);
    if (err == UC_ERR_OK) {
        copy_x86_groups(dst, bytes, size, element, 1);
    }
    free(bytes);
    return err;
#else
    TEST_ASSERT(element && size % element == 0);
    return uc_mem_read(uc, address, dst, size);
#endif
}

#define WRITE_VECTOR(uc, reg, src)                                             \
    x86_write_vector((uc), (reg), (src), sizeof(*(src)))
#define READ_VECTOR(uc, reg, dst)                                              \
    x86_read_vector((uc), (reg), (dst), sizeof(*(dst)))
#define WRITE_VALUES(uc, addr, src, bytes)                                     \
    x86_write_values((uc), (addr), (src), (bytes), sizeof(*(src)))
#define READ_VALUES(uc, addr, dst, bytes)                                      \
    x86_read_values((uc), (addr), (dst), (bytes), sizeof(*(dst)))
#endif
