/* SPDX-License-Identifier: GPL-2.0-or-later
 * Check first translation, allocation failure and retry on Linux.
 * Copyright (c) 2026 NeverD contributors
 */
#include "unicorn_test.h"

#include <errno.h>
#include <sys/mman.h>

enum {
    Code = 0x10000,
    Page = 4096,
    InitialSize = 4u << 20,
    LaterSize = 8u << 20,
    Increment = 3,
    Steps = 32,
};

static unsigned attempts;
static bool refuse;

extern void *__real_mmap(void *, size_t, int, int, int, off_t);

void *__wrap_mmap(void *addr, size_t size, int prot, int flags, int fd,
                  off_t offset)
{
    if (prot & PROT_EXEC) {
        ++attempts;
        TEST_CHECK(size == InitialSize);
        if (refuse) {
            errno = ENOMEM;
            return MAP_FAILED;
        }
    }
    return __real_mmap(addr, size, prot, flags, fd, offset);
}

/* Both names use the same offset type on 64-bit Linux. */
void *__wrap_mmap64(void *addr, size_t size, int prot, int flags, int fd,
                    off_t offset)
{
    return __wrap_mmap(addr, size, prot, flags, fd, offset);
}

static uc_engine *prepare(uc_mode mode)
{
    const uint8_t code[] = {
        0x83, 0xc0, 1, 0x83, 0xc0, 2, /* add eax,1; add eax,2 */
        0x2e, 0x0f, 0xc8, 0xeb, 0     /* prefixed bswap eax; jmp +0 */
    };
    uc_engine *uc;
    uint32_t bytes, eax = 0;

    attempts = 0;
    refuse = false;
    OK(uc_open(UC_ARCH_X86, mode, &uc));
    OK(uc_ctl_set_tcg_buffer_size(uc, InitialSize));
    OK(uc_ctl_get_tcg_buffer_size(uc, &bytes));
    TEST_CHECK(bytes == InitialSize);
    OK(uc_mem_map(uc, Code, Page, UC_PROT_ALL));
    OK(uc_mem_write(uc, Code, code, sizeof(code)));
    OK(uc_emu_start(uc, Code, Code + 3, 0, 1));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 1);
    OK(uc_ctl_flush_tb(uc));
    TEST_CHECK(attempts == 0);
    return uc;
}

static void test_scalar_only(void)
{
    uc_engine *uc = prepare(UC_MODE_64);
    uint32_t eax;

    /* An optional native compilation failure must leave the prefix usable. */
    refuse = true;
    for (unsigned i = 0; i < Steps; ++i) {
        OK(uc_emu_start(uc, Code, Code + 6, 0, 2));
    }
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 1 + Steps * Increment);
    OK(uc_close(uc));
}

static void test_retry(bool request)
{
    uc_engine *uc = prepare(request ? UC_MODE_32 : UC_MODE_64);
    uc_tb tb;
    uint32_t bytes, eax;
    uint64_t rip;

    /* A control write after initialization never resizes a live engine. */
    OK(uc_ctl_set_tcg_buffer_size(uc, LaterSize));
    refuse = true;
    if (request) {
        uc_assert_err(UC_ERR_NOMEM, uc_ctl_request_cache(uc, Code + 6, &tb));
    } else {
        uc_assert_err(UC_ERR_NOMEM, uc_emu_start(uc, Code + 6, Code + 11, 0, 0));
        OK(uc_reg_read(uc, UC_X86_REG_RIP, &rip));
        TEST_CHECK(rip == Code + 6);
    }
    TEST_CHECK(attempts == 1);
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == 1);
    OK(uc_ctl_flush_tb(uc));
    refuse = false;
    if (request) {
        OK(uc_ctl_request_cache(uc, Code + 6, &tb));
        TEST_CHECK(tb.pc == Code + 6 && tb.size == 5);
    }
    OK(uc_emu_start(uc, Code + 6, Code + 11, 0, 0));
    OK(uc_reg_read(uc, UC_X86_REG_EAX, &eax));
    TEST_CHECK(eax == (1u << 24));
    OK(uc_ctl_get_tcg_buffer_size(uc, &bytes));
    TEST_CHECK(bytes == LaterSize);
    TEST_CHECK(attempts == 2);
    OK(uc_close(uc));
}

static void test_request(void)
{
    test_retry(true);
}

static void test_execute(void)
{
    test_retry(false);
}

TEST_LIST = {
    {"scalar_only", test_scalar_only},
    {"request", test_request},
    {"execute", test_execute},
    {NULL, NULL},
};
