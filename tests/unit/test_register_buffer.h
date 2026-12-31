/* Unaligned register tests, NeverD contributors, 2026-12-30.
 * Licensed under the same terms as the Unicorn unit tests. */
#ifndef UNICORN_TEST_REGISTER_BUFFER_H
#define UNICORN_TEST_REGISTER_BUFFER_H

#include "unicorn_test.h"

/* Exercise the same register in a live CPU and an independent saved state.
 * Odd byte offsets exercise the API without assuming natural alignment. */
static inline void check_register_buffer(uc_engine *uc, int id,
                                         const void *expected, size_t width)
{
    union {
        uint64_t align;
        uint8_t data[2 * sizeof(uint64_t) + 2];
    } src, dst, want;
    uc_context *ctx;
    size_t size;

    TEST_ASSERT(width > 0 && width <= sizeof(src.data) - 2);
    memset(src.data, 0x5a, sizeof(src.data));
    memcpy(src.data + 1, expected, width);
    memcpy(want.data, src.data, sizeof(want.data));
    OK(uc_context_alloc(uc, &ctx));
    OK(uc_context_save(uc, ctx));

    size = width - 1;
    uc_assert_err(UC_ERR_OVERFLOW, uc_reg_write2(uc, id, src.data + 1, &size));
    size = width;
    OK(uc_reg_write2(uc, id, src.data + 1, &size));
    TEST_CHECK(size == width);
    memset(dst.data, 0x5a, sizeof(dst.data));
    size = sizeof(dst.data) - 1;
    OK(uc_reg_read2(uc, id, dst.data + 1, &size));
    TEST_CHECK(size == width);
    TEST_CHECK(!memcmp(dst.data, want.data, sizeof(want.data)));

    OK(uc_context_restore(uc, ctx));
    size = width;
    OK(uc_context_reg_write2(ctx, id, src.data + 1, &size));
    TEST_CHECK(size == width);
    memset(dst.data, 0x5a, sizeof(dst.data));
    size = sizeof(dst.data) - 1;
    OK(uc_context_reg_read2(ctx, id, dst.data + 1, &size));
    TEST_CHECK(size == width);
    TEST_CHECK(!memcmp(dst.data, want.data, sizeof(want.data)));
    TEST_CHECK(!memcmp(src.data, want.data, sizeof(want.data)));

    OK(uc_context_restore(uc, ctx));
    memset(dst.data, 0x5a, sizeof(dst.data));
    size = width;
    OK(uc_reg_read2(uc, id, dst.data + 1, &size));
    TEST_CHECK(size == width);
    TEST_CHECK(!memcmp(dst.data, want.data, sizeof(want.data)));
    OK(uc_context_free(ctx));
}

#endif
